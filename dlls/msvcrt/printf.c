/* printf.c - the printf formatter, msvcrt.dll flavour.
 *
 * Floating point: the double is converted to decimal EXACTLY (big-integer
 * arithmetic), rounded to 17 significant digits, and then to the requested
 * precision, with digits past the 17th printed as 0. That double rounding
 * and the 3-digit exponent ("1e+006") are what Windows' msvcrt.dll does
 * (UCRT behaves differently; it will get its own mode in ucrtbase).
 *
 * Lengths: h hh l(=32 bit) ll L(=double) I I32 I64 j z t.
 * Conversions: d i u o x X c C s S p n e E f F g G a A %.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "crt.h"

#define SIG_DIGITS 17

/* ------------------------------------------------------------------ */
/* exact double -> 17 significant decimal digits                       */

#define BN_WORDS 40                          /* 1280 bits */
typedef struct { uint32_t w[BN_WORDS]; int n; } bignum;

static void bn_from_u64(bignum *b, uint64_t v)
{
    b->n = 0;
    while (v) { b->w[b->n++] = (uint32_t)v; v >>= 32; }
}

static void bn_shl(bignum *b, int bits)
{
    int words = bits / 32, r = bits % 32;
    if (!b->n) return;
    for (int i = b->n - 1; i >= 0; i--) {
        uint64_t v = (uint64_t)b->w[i] << r;
        if (i + words + 1 < BN_WORDS) b->w[i + words + 1] |= (uint32_t)(v >> 32);
        b->w[i + words] = (uint32_t)v;
    }
    for (int i = 0; i < words; i++) b->w[i] = 0;
    b->n += words + 1;
    while (b->n && !b->w[b->n - 1]) b->n--;
}

/* b = b / d, returns remainder */
static uint32_t bn_divmod(bignum *b, uint32_t d)
{
    uint64_t rem = 0;
    for (int i = b->n - 1; i >= 0; i--) {
        uint64_t cur = (rem << 32) | b->w[i];
        b->w[i] = (uint32_t)(cur / d);
        rem = cur % d;
    }
    while (b->n && !b->w[b->n - 1]) b->n--;
    return (uint32_t)rem;
}

/* b = b * m, returns the bits above `frac_bits` as the overflow digit and
 * keeps b < 2^frac_bits */
static uint32_t bn_mul_take(bignum *b, uint32_t m, int frac_bits)
{
    uint64_t carry = 0;
    for (int i = 0; i < b->n; i++) {
        uint64_t v = (uint64_t)b->w[i] * m + carry;
        b->w[i] = (uint32_t)v;
        carry = v >> 32;
    }
    if (carry && b->n < BN_WORDS) b->w[b->n++] = (uint32_t)carry;
    /* extract integer part (bits >= frac_bits) */
    int wi = frac_bits / 32, bi = frac_bits % 32;
    uint64_t hi = 0;
    for (int i = b->n - 1; i >= wi; i--) {
        uint64_t part = (i == wi) ? (b->w[i] >> bi) : ((uint64_t)b->w[i] << (32 * (i - wi) - bi));
        hi |= part;
    }
    for (int i = wi + 1; i < b->n; i++) b->w[i] = 0;
    if (wi < b->n) b->w[wi] &= bi ? ((1u << bi) - 1) : 0;
    while (b->n && !b->w[b->n - 1]) b->n--;
    return (uint32_t)hi;
}

/* digits[0..16] and dexp such that |x| ~= 0.d0d1...d16 * 10^dexp.
 * x must be finite and non-zero. */
static void double_to_digits(double x, char digits[SIG_DIGITS], int *dexp)
{
    union { double d; uint64_t u; } u = { x };
    int bexp = (int)((u.u >> 52) & 0x7FF);
    uint64_t mant = u.u & ((1ULL << 52) - 1);
    if (bexp) mant |= 1ULL << 52; else bexp = 1;
    int e2 = bexp - 1075;                         /* x = mant * 2^e2 */

    char buf[400];                                 /* significant digits (we need 18) */
    int nd = 0, exp10 = 0, sticky = 0;

    if (e2 >= 0) {
        bignum b;
        memset(&b, 0, sizeof b);
        bn_from_u64(&b, mant);
        bn_shl(&b, e2);
        char tmp[400];
        int nt = 0;
        while (b.n) {                              /* 9 digits at a time, least significant first */
            uint32_t r = bn_divmod(&b, 1000000000u);
            for (int k = 0; k < 9; k++) { tmp[nt++] = (char)('0' + r % 10); r /= 10; }
        }
        while (nt > 1 && tmp[nt - 1] == '0') nt--;
        exp10 = nt;
        for (int i = nt - 1; i >= 0; i--) {
            if (nd < 18) buf[nd++] = tmp[i];
            else if (tmp[i] != '0') sticky = 1;
        }
    } else {
        int k = -e2;
        uint64_t ip = k < 64 ? mant >> k : 0;
        bignum f;
        memset(&f, 0, sizeof f);
        bn_from_u64(&f, k < 64 ? (mant & ((1ULL << k) - 1)) : mant);
        if (ip) {
            char tmp[24];
            int nt = 0;
            while (ip) { tmp[nt++] = (char)('0' + ip % 10); ip /= 10; }
            exp10 = nt;
            for (int i = nt - 1; i >= 0; i--) buf[nd++] = tmp[i];
        }
        while (nd < 18 && f.n) {
            uint32_t d = bn_mul_take(&f, 10, k);
            if (!nd && !d) { exp10--; continue; }  /* leading zeros of the fraction */
            buf[nd++] = (char)('0' + d);
        }
        if (f.n) sticky = 1;
    }
    while (nd < 18) buf[nd++] = '0';
    (void)sticky;

    /* round to 17 significant digits, half up on the 18th (msvcrt) */
    if (buf[17] >= '5') {
        int i = 16;
        while (i >= 0 && buf[i] == '9') buf[i--] = '0';
        if (i >= 0) buf[i]++;
        else { buf[0] = '1'; exp10++; }
    }
    memcpy(digits, buf, SIG_DIGITS);
    *dexp = exp10;
}

/* Round the digit string (implicit zeros after SIG_DIGITS) keeping `keep`
 * significant digits, half up. out gets max(keep,0) digits (+carry). */
static int round_at(const char *in, int keep, char *out, int *dexp)
{
    if (keep < 0) return 0;
    if (keep == 0) {                                /* 0.6 rounded to no digits -> 1 at the next position */
        if (in[0] < '5') return 0;
        out[0] = '1';
        (*dexp)++;
        return 1;
    }
    for (int i = 0; i < keep; i++) out[i] = i < SIG_DIGITS ? in[i] : '0';
    char next = keep < SIG_DIGITS ? in[keep] : '0';
    if (next >= '5') {
        int i = keep - 1;
        while (i >= 0 && out[i] == '9') out[i--] = '0';
        if (i >= 0) out[i]++;
        else {                                      /* 999 -> 1000: one more digit */
            memmove(out + 1, out, (size_t)keep);
            out[0] = '1';
            (*dexp)++;
            return keep + 1;
        }
    }
    return keep;
}

/* ------------------------------------------------------------------ */
/* output helpers                                                      */

typedef struct {
    int left, plus, space, alt, zero;
    int width, prec;                               /* prec < 0: not given */
} spec;

static void put(crt_sink *s, const char *p, size_t n)
{
    if (n) s->put(s->ctx, p, n);
    s->count += n;
}

static void pad(crt_sink *s, char c, int n)
{
    char b[32];
    memset(b, c, sizeof b);
    while (n > 0) { int k = n > 32 ? 32 : n; put(s, b, (size_t)k); n -= k; }
}

/* prefix = sign / 0x; body = digits. zero padding goes between them. */
static void field(crt_sink *s, const spec *sp, const char *prefix, const char *body, size_t blen, int zero_ok)
{
    size_t plen = strlen(prefix);
    int padn = sp->width - (int)(plen + blen);
    if (!sp->left && !(sp->zero && zero_ok)) pad(s, ' ', padn);
    put(s, prefix, plen);
    if (!sp->left && sp->zero && zero_ok) pad(s, '0', padn);
    put(s, body, blen);
    if (sp->left) pad(s, ' ', padn);
}

static const char *sign_of(int neg, const spec *sp)
{
    return neg ? "-" : sp->plus ? "+" : sp->space ? " " : "";
}

static size_t fmt_exp(char *p, int e, char ech)
{
    size_t n = 0;
    p[n++] = ech;
    p[n++] = e < 0 ? '-' : '+';
    if (e < 0) e = -e;
    p[n++] = (char)('0' + e / 100);                 /* msvcrt: at least 3 exponent digits */
    p[n++] = (char)('0' + (e / 10) % 10);
    p[n++] = (char)('0' + e % 10);
    return n;
}

/* f-style body from digits */
static size_t body_f(char *out, const char *dig, int dexp, int prec, int alt)
{
    char r[720];                                    /* up to 309 integer digits + 340 decimals */
    int de = dexp;
    int nr = round_at(dig, dexp + prec, r, &de);
    size_t n = 0;
    if (de > 0) for (int i = 0; i < de; i++) out[n++] = i < nr ? r[i] : '0';
    else out[n++] = '0';
    if (prec > 0 || alt) out[n++] = '.';
    for (int i = 0; i < prec; i++) {
        int pos = de + i;
        out[n++] = (pos >= 0 && pos < nr) ? r[pos] : '0';
    }
    return n;
}

/* e-style body from digits */
static size_t body_e(char *out, const char *dig, int dexp, int prec, int alt, char ech, int is_zero)
{
    char r[400];
    int de = dexp;
    int nr = is_zero ? prec + 1 : round_at(dig, prec + 1, r, &de);
    if (is_zero) memset(r, '0', (size_t)nr);
    size_t n = 0;
    out[n++] = r[0];
    if (prec > 0 || alt) out[n++] = '.';
    for (int i = 1; i <= prec; i++) out[n++] = i < nr ? r[i] : '0';
    n += fmt_exp(out + n, is_zero ? 0 : de - 1, ech);
    return n;
}

static void fmt_float(crt_sink *s, spec sp, char conv, double v)
{
    union { double d; uint64_t u; } u = { v };
    int neg = (int)(u.u >> 63);
    int upper = conv == 'E' || conv == 'G' || conv == 'F' || conv == 'A';
    char out[800];                                   /* every frame stays < 4 KiB: no ___chkstk_ms */
    size_t n;

    if (((u.u >> 52) & 0x7FF) == 0x7FF) {           /* msvcrt spellings */
        const char *t = (u.u & ((1ULL << 52) - 1)) ? (neg ? "1.#IND" : "1.#QNAN") : "1.#INF";
        if ((u.u & ((1ULL << 52) - 1)) && neg) neg = 1;
        field(s, &sp, sign_of(neg, &sp), t, strlen(t), 0);
        return;
    }
    if (neg) v = -v;
    int prec = sp.prec < 0 ? 6 : sp.prec;
    if (prec > 340) prec = 340;
    int is_zero = v == 0.0;
    char dig[SIG_DIGITS];
    int dexp = 1;
    if (is_zero) memset(dig, '0', sizeof dig);
    else double_to_digits(v, dig, &dexp);

    switch (conv) {
    case 'f': case 'F':
        n = body_f(out, dig, is_zero ? 1 : dexp, prec, sp.alt);
        break;
    case 'e': case 'E':
        n = body_e(out, dig, dexp, prec, sp.alt, upper ? 'E' : 'e', is_zero);
        break;
    default: {                                       /* g / G */
        int p = prec ? prec : 1;
        int x = 0;
        if (!is_zero) {
            char r[400];
            int de = dexp;
            round_at(dig, p, r, &de);
            x = de - 1;
        }
        if (x < -4 || x >= p) n = body_e(out, dig, dexp, p - 1, sp.alt, upper ? 'E' : 'e', is_zero);
        else n = body_f(out, dig, is_zero ? 1 : dexp, p - 1 - x, sp.alt);
        if (!sp.alt) {                               /* strip trailing zeros of the mantissa */
            char *e = memchr(out, upper ? 'E' : 'e', n);
            size_t mlen = e ? (size_t)(e - out) : n;
            if (memchr(out, '.', mlen)) {
                size_t m = mlen;
                while (m && out[m - 1] == '0') m--;
                if (m && out[m - 1] == '.') m--;
                if (e) memmove(out + m, e, n - mlen);
                n = n - (mlen - m);
            }
        }
        break;
    }
    }
    field(s, &sp, sign_of(neg, &sp), out, n, 1);
}

static void fmt_hexfloat(crt_sink *s, spec sp, char conv, double v)
{
    union { double d; uint64_t u; } u = { v };
    int neg = (int)(u.u >> 63);
    int bexp = (int)((u.u >> 52) & 0x7FF);
    uint64_t mant = u.u & ((1ULL << 52) - 1);
    const char *hex = conv == 'A' ? "0123456789ABCDEF" : "0123456789abcdef";
    char out[64], prefix[4];
    size_t n = 0;
    int e = bexp ? bexp - 1023 : (mant ? -1022 : 0);
    int prec = sp.prec < 0 ? 13 : (sp.prec > 13 ? 13 : sp.prec);
    if (prec < 13) {                                 /* round the mantissa */
        int drop = (13 - prec) * 4;
        uint64_t half = 1ULL << (drop - 1);
        uint64_t full = (bexp ? 1ULL << 52 : 0) | mant;
        full = (full + half) >> drop << drop;
        if (full >> 53) { full >>= 1; e++; }
        mant = full & ((1ULL << 52) - 1);
        bexp = bexp ? bexp : (full >> 52 ? 1 : 0);
    }
    out[n++] = bexp ? '1' : '0';
    if (prec || sp.alt) out[n++] = '.';
    for (int i = 0; i < prec; i++) out[n++] = hex[(mant >> (48 - 4 * i)) & 15];
    out[n++] = conv == 'A' ? 'P' : 'p';
    out[n++] = e < 0 ? '-' : '+';
    char tmp[8];
    int t = 0, ae = e < 0 ? -e : e;
    do { tmp[t++] = (char)('0' + ae % 10); ae /= 10; } while (ae);
    while (t) out[n++] = tmp[--t];
    prefix[0] = 0;
    strcpy(prefix, sign_of(neg, &sp));
    strcat(prefix, conv == 'A' ? "0X" : "0x");
    field(s, &sp, prefix, out, n, 1);
}

static void fmt_int(crt_sink *s, spec sp, char conv, uint64_t uv, int neg)
{
    char out[80];
    size_t n = 0;
    unsigned base = conv == 'o' ? 8 : (conv == 'x' || conv == 'X' || conv == 'p') ? 16 : 10;
    const char *dig = (conv == 'X' || conv == 'p') ? "0123456789ABCDEF" : "0123456789abcdef";
    char tmp[70];
    int t = 0;
    while (uv) { tmp[t++] = dig[uv % base]; uv /= base; }
    int prec = sp.prec < 0 ? 1 : sp.prec;
    int zeros = prec > t ? prec - t : 0;
    if (conv == 'o' && sp.alt && zeros == 0 && (t == 0 || tmp[t - 1] != '0')) zeros = 1;
    for (int i = 0; i < zeros; i++) out[n++] = '0';
    while (t) out[n++] = tmp[--t];

    char prefix[4] = "";
    if (conv == 'd' || conv == 'i') strcpy(prefix, sign_of(neg, &sp));
    else if (sp.alt && (conv == 'x' || conv == 'X') && n && !(n == (size_t)zeros && zeros))
        strcpy(prefix, conv == 'x' ? "0x" : "0X");
    field(s, &sp, prefix, out, n, sp.prec < 0);
}

static void put_wide(crt_sink *s, spec *sp, const WCHAR *w, int wlen)
{
    char tmp[512];
    if (wlen < 0) wlen = (int)wcslen(w);
    /* precision counts output bytes; convert in pieces */
    int total = WideCharToMultiByte(65001, 0, w, wlen, NULL, 0, NULL, NULL);
    if (sp->prec >= 0 && total > sp->prec) total = sp->prec;
    int padn = sp->width - total;
    if (!sp->left) pad(s, ' ', padn);
    int done = 0, wi = 0;
    while (done < total && wi < wlen) {
        int chunk = wlen - wi > 120 ? 120 : wlen - wi;
        int k = WideCharToMultiByte(65001, 0, w + wi, chunk, tmp, sizeof tmp, NULL, NULL);
        if (done + k > total) k = total - done;
        put(s, tmp, (size_t)k);
        done += k;
        wi += chunk;
    }
    if (sp->left) pad(s, ' ', padn);
}

/* ------------------------------------------------------------------ */

int crt_vformat(crt_sink *s, const char *f, va_list ap)
{
    while (*f) {
        if (*f != '%') {
            const char *p = f;
            while (*p && *p != '%') p++;
            put(s, f, (size_t)(p - f));
            f = p;
            continue;
        }
        f++;
        spec sp = { 0, 0, 0, 0, 0, 0, -1 };
        for (;; f++) {
            if (*f == '-') sp.left = 1;
            else if (*f == '+') sp.plus = 1;
            else if (*f == ' ') sp.space = 1;
            else if (*f == '#') sp.alt = 1;
            else if (*f == '0') sp.zero = 1;
            else break;
        }
        if (*f == '*') { sp.width = va_arg(ap, int); if (sp.width < 0) { sp.left = 1; sp.width = -sp.width; } f++; }
        else while (*f >= '0' && *f <= '9') sp.width = sp.width * 10 + (*f++ - '0');
        if (*f == '.') {
            f++;
            sp.prec = 0;
            if (*f == '*') { sp.prec = va_arg(ap, int); f++; if (sp.prec < 0) sp.prec = -1; }
            else while (*f >= '0' && *f <= '9') sp.prec = sp.prec * 10 + (*f++ - '0');
        }

        int len = 0;   /* 1=h 2=hh 3=l 4=ll/I64 5=L 6=I/z/t/j(64) 7=w */
        if (f[0] == 'h' && f[1] == 'h') { len = 2; f += 2; }
        else if (f[0] == 'h') { len = 1; f++; }
        else if (f[0] == 'l' && f[1] == 'l') { len = 4; f += 2; }
        else if (f[0] == 'l') { len = 3; f++; }
        else if (f[0] == 'L') { len = 5; f++; }
        else if (f[0] == 'w') { len = 7; f++; }
        else if (f[0] == 'I' && f[1] == '6' && f[2] == '4') { len = 4; f += 3; }
        else if (f[0] == 'I' && f[1] == '3' && f[2] == '2') { len = 0; f += 3; }
        else if (f[0] == 'I' || f[0] == 'z' || f[0] == 't' || f[0] == 'j') { len = 6; f++; }

        char c = *f;
        if (!c) break;
        f++;
        switch (c) {
        case 'd': case 'i': {
            int64_t v = (len == 4 || len == 6) ? va_arg(ap, int64_t) : (int64_t)va_arg(ap, int);
            if (len == 1) v = (short)v;
            if (len == 2) v = (signed char)v;
            fmt_int(s, sp, c, v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v, v < 0);
            break;
        }
        case 'u': case 'o': case 'x': case 'X': {
            uint64_t v = (len == 4 || len == 6) ? va_arg(ap, uint64_t) : (uint64_t)va_arg(ap, unsigned);
            if (len == 1) v = (unsigned short)v;
            if (len == 2) v = (unsigned char)v;
            fmt_int(s, sp, c, v, 0);
            break;
        }
        case 'p': {
            spec ps = sp;
            ps.prec = 16;                            /* msvcrt: 16 uppercase hex digits */
            fmt_int(s, ps, 'p', (uint64_t)(uintptr_t)va_arg(ap, void *), 0);
            break;
        }
        case 'c': case 'C': {
            int wide = (c == 'C' && len != 1) || len == 3 || len == 7;
            if (wide) {
                WCHAR w = (WCHAR)va_arg(ap, int);
                spec ws = sp;
                ws.prec = -1;
                put_wide(s, &ws, &w, 1);
            } else {
                char ch = (char)va_arg(ap, int);
                field(s, &sp, "", &ch, 1, 0);
            }
            break;
        }
        case 's': case 'S': {
            int wide = (c == 'S' && len != 1) || len == 3 || len == 7;
            if (wide) {
                const WCHAR *w = va_arg(ap, const WCHAR *);
                if (!w) w = u"(null)";
                put_wide(s, &sp, w, -1);
            } else {
                const char *str = va_arg(ap, const char *);
                if (!str) str = "(null)";
                size_t n = sp.prec >= 0 ? strnlen(str, (size_t)sp.prec) : strlen(str);
                field(s, &sp, "", str, n, 0);
            }
            break;
        }
        case 'e': case 'E': case 'f': case 'F': case 'g': case 'G':
            fmt_float(s, sp, c, va_arg(ap, double));
            break;
        case 'a': case 'A':
            fmt_hexfloat(s, sp, c, va_arg(ap, double));
            break;
        case 'n': {
            void *p = va_arg(ap, void *);
            if (len == 1) *(short *)p = (short)s->count;
            else if (len == 4 || len == 6) *(int64_t *)p = (int64_t)s->count;
            else *(int *)p = (int)s->count;
            break;
        }
        case '%':
            put(s, "%", 1);
            break;
        default:
            put(s, &c, 1);                           /* msvcrt prints unknown conversions literally */
            break;
        }
    }
    return (int)s->count;
}

/* ------------------------------------------------------------------ */
/* the printf family                                                  */

typedef struct { char *buf; size_t cap, len; int overflow; } strsink;

static void str_put(void *ctx, const char *p, size_t n)
{
    strsink *ss = ctx;
    for (size_t i = 0; i < n; i++) {
        if (ss->len < ss->cap) ss->buf[ss->len] = p[i];
        else ss->overflow = 1;
        ss->len++;
    }
}

static void count_put(void *ctx, const char *p, size_t n) { (void)ctx; (void)p; (void)n; }

static void file_put(void *ctx, const char *p, size_t n) { fwrite(p, 1, n, (FILE *)ctx); }

CRT int _vsnprintf(char *buf, size_t count, const char *fmt, va_list ap)
{
    strsink ss = { buf, count, 0, 0 };
    crt_sink s = { str_put, &ss, 0 };
    crt_vformat(&s, fmt, ap);
    if (ss.len < count) { buf[ss.len] = 0; return (int)ss.len; }
    if (ss.len == count) return (int)count;           /* fits exactly: no terminator (msvcrt) */
    return -1;
}

CRT int _snprintf(char *buf, size_t count, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = _vsnprintf(buf, count, fmt, ap);
    va_end(ap);
    return r;
}

CRT int vsprintf(char *buf, const char *fmt, va_list ap)
{
    return _vsnprintf(buf, (size_t)-1 >> 1, fmt, ap);
}

CRT int sprintf(char *buf, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = vsprintf(buf, fmt, ap);
    va_end(ap);
    return r;
}

CRT int _vscprintf(const char *fmt, va_list ap)
{
    crt_sink s = { count_put, NULL, 0 };
    return crt_vformat(&s, fmt, ap);
}

CRT int _scprintf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = _vscprintf(fmt, ap);
    va_end(ap);
    return r;
}

CRT int vfprintf(FILE *f, const char *fmt, va_list ap)
{
    crt_lock(LOCK_STREAMS);
    crt_sink s = { file_put, f, 0 };
    int r = crt_vformat(&s, fmt, ap);
    crt_unlock(LOCK_STREAMS);
    return (f->_flag & _IOERR) ? -1 : r;
}

CRT int fprintf(FILE *f, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = vfprintf(f, fmt, ap);
    va_end(ap);
    return r;
}

CRT int vprintf(const char *fmt, va_list ap) { return vfprintf(&_iob[1], fmt, ap); }

CRT int printf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = vfprintf(&_iob[1], fmt, ap);
    va_end(ap);
    return r;
}
