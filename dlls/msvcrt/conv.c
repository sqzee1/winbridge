/* conv.c - number conversions, qsort/bsearch, rand, abs/div.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "crt.h"

int isspace(int c);

/* ---------------- string -> integer ---------------- */

static int digit_val(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'z') return c - 'a' + 10;
    if (c >= 'A' && c <= 'Z') return c - 'A' + 10;
    return 99;
}

/* Generic strtoX: parses into uint64 with overflow detection.
 * max_pos/max_neg: limits of the target type. */
static uint64_t parse_int(const char *s, char **end, int base, uint64_t max_pos, uint64_t max_neg, int is_signed, int *neg_out)
{
    const char *p = s;
    while (isspace((unsigned char)*p)) p++;
    int neg = 0;
    if (*p == '+' || *p == '-') neg = *p++ == '-';
    if ((base == 0 || base == 16) && p[0] == '0' && (p[1] == 'x' || p[1] == 'X') && digit_val((unsigned char)p[2]) < 16) {
        p += 2;
        base = 16;
    } else if (base == 0) {
        base = p[0] == '0' ? 8 : 10;
    }
    if (base < 2 || base > 36) { if (end) *end = (char *)s; crt_set_errno(EINVAL); return 0; }

    uint64_t v = 0;
    int any = 0, overflow = 0;
    for (;; p++) {
        int d = digit_val((unsigned char)*p);
        if (d >= base) break;
        any = 1;
        if (v > (UINT64_MAX - (uint64_t)d) / (uint64_t)base) overflow = 1;
        else v = v * (uint64_t)base + (uint64_t)d;
    }
    if (end) *end = (char *)(any ? p : s);
    if (!any) return 0;

    uint64_t limit = neg ? max_neg : max_pos;
    if (overflow || v > limit) {
        crt_set_errno(ERANGE);
        *neg_out = neg;
        return is_signed ? limit : max_pos;          /* signed: clamp; unsigned: UINT_MAX */
    }
    *neg_out = neg;
    return v;
}

CRT long strtol(const char *s, char **end, int base)
{
    int neg;
    uint64_t v = parse_int(s, end, base, 0x7FFFFFFF, 0x80000000ULL, 1, &neg);
    return neg ? (long)(0 - (int64_t)v) : (long)v;
}

CRT unsigned long strtoul(const char *s, char **end, int base)
{
    int neg;
    uint64_t v = parse_int(s, end, base, 0xFFFFFFFFULL, 0xFFFFFFFFULL, 0, &neg);
    return (unsigned long)(neg ? 0 - v : v);
}

CRT int64_t _strtoi64(const char *s, char **end, int base)
{
    int neg;
    uint64_t v = parse_int(s, end, base, 0x7FFFFFFFFFFFFFFFULL, 0x8000000000000000ULL, 1, &neg);
    return neg ? (int64_t)(0 - v) : (int64_t)v;
}

CRT uint64_t _strtoui64(const char *s, char **end, int base)
{
    int neg;
    uint64_t v = parse_int(s, end, base, UINT64_MAX, UINT64_MAX, 0, &neg);
    return neg ? 0 - v : v;
}

CRT int     atoi(const char *s)    { return (int)strtol(s, NULL, 10); }
CRT long    atol(const char *s)    { return strtol(s, NULL, 10); }
CRT int64_t _atoi64(const char *s) { return _strtoi64(s, NULL, 10); }

static size_t w_to_a_digits(const WCHAR *w, char *out, size_t cap)
{
    size_t i = 0;
    for (; w[i] && i + 1 < cap; i++) out[i] = w[i] < 128 ? (char)w[i] : '?';
    out[i] = 0;
    return i;
}

CRT long wcstol(const WCHAR *s, WCHAR **end, int base)
{
    char tmp[128], *e;
    w_to_a_digits(s, tmp, sizeof tmp);
    long v = strtol(tmp, &e, base);
    if (end) *end = (WCHAR *)s + (e - tmp);
    return v;
}

CRT unsigned long wcstoul(const WCHAR *s, WCHAR **end, int base)
{
    char tmp[128], *e;
    w_to_a_digits(s, tmp, sizeof tmp);
    unsigned long v = strtoul(tmp, &e, base);
    if (end) *end = (WCHAR *)s + (e - tmp);
    return v;
}

CRT int _wtoi(const WCHAR *s) { return (int)wcstol(s, NULL, 10); }

/* ---------------- string -> double ----------------
 * Decimal digits are accumulated exactly (up to 19), the power of ten is
 * applied in long double (80-bit on mingw). Close to correctly rounded;
 * an exact algorithm can replace it if a program needs bit-exact parsing. */

CRT double strtod(const char *s, char **end)
{
    const char *p = s;
    while (isspace((unsigned char)*p)) p++;
    int neg = 0;
    if (*p == '+' || *p == '-') neg = *p++ == '-';

    uint64_t mant = 0;
    int digits = 0, exp10 = 0, any = 0;
    for (; *p >= '0' && *p <= '9'; p++, any = 1) {
        if (digits < 19) { mant = mant * 10 + (uint64_t)(*p - '0'); if (mant) digits++; }
        else exp10++;
    }
    if (*p == '.') {
        p++;
        for (; *p >= '0' && *p <= '9'; p++, any = 1) {
            if (digits < 19) { mant = mant * 10 + (uint64_t)(*p - '0'); if (mant) digits++; exp10--; }
        }
    }
    if (!any) { if (end) *end = (char *)s; return 0.0; }
    if (*p == 'e' || *p == 'E') {
        const char *q = p + 1;
        int eneg = 0, ev = 0, eany = 0;
        if (*q == '+' || *q == '-') eneg = *q++ == '-';
        for (; *q >= '0' && *q <= '9'; q++, eany = 1) if (ev < 100000) ev = ev * 10 + (*q - '0');
        if (eany) { exp10 += eneg ? -ev : ev; p = q; }
    }
    if (end) *end = (char *)p;

    long double v = (long double)mant;
    long double base = 10.0L;
    int e = exp10 < 0 ? -exp10 : exp10;
    long double scale = 1.0L;
    while (e) {                                      /* exponentiation by squaring */
        if (e & 1) scale *= base;
        base *= base;
        e >>= 1;
    }
    v = exp10 < 0 ? v / scale : v * scale;
    double r = (double)v;
    if (mant && (r == 0.0 || r > 1.7976931348623157e308)) crt_set_errno(ERANGE);
    return neg ? -r : r;
}

CRT double atof(const char *s) { return strtod(s, NULL); }

/* ---------------- integer -> string ---------------- */

static char *u64_to_str(uint64_t v, char *buf, int base, int neg)
{
    char tmp[72];
    int t = 0;
    if (base < 2 || base > 36) { buf[0] = 0; return buf; }
    do { tmp[t++] = "0123456789abcdefghijklmnopqrstuvwxyz"[v % (unsigned)base]; v /= (unsigned)base; } while (v);
    char *p = buf;
    if (neg) *p++ = '-';
    while (t) *p++ = tmp[--t];
    *p = 0;
    return buf;
}

CRT char *_itoa(int v, char *buf, int base)
{
    if (base == 10 && v < 0) return u64_to_str((uint64_t)0 - (uint64_t)(int64_t)v, buf, 10, 1);
    return u64_to_str((uint32_t)v, buf, base, 0);
}
CRT char *_ltoa(long v, char *buf, int base)           { return _itoa((int)v, buf, base); }
CRT char *_ultoa(unsigned long v, char *buf, int base) { return u64_to_str(v, buf, base, 0); }
CRT char *_i64toa(int64_t v, char *buf, int base)
{
    if (base == 10 && v < 0) return u64_to_str((uint64_t)0 - (uint64_t)v, buf, 10, 1);
    return u64_to_str((uint64_t)v, buf, base, 0);
}
CRT char *_ui64toa(uint64_t v, char *buf, int base)    { return u64_to_str(v, buf, base, 0); }

/* ---------------- qsort / bsearch ---------------- */

typedef int (*cmp_fn)(const void *, const void *);

static void swap_bytes(char *a, char *b, size_t n)
{
    while (n--) { char t = *a; *a++ = *b; *b++ = t; }
}

/* introsort-lite: quicksort with median of three, insertion sort for small parts */
static void qsort_r(char *base, size_t n, size_t sz, cmp_fn cmp, int depth)
{
    while (n > 8) {
        if (depth-- == 0) {                          /* fall back to heap-free shell sort */
            for (size_t gap = n / 2; gap; gap /= 2)
                for (size_t i = gap; i < n; i++)
                    for (size_t j = i; j >= gap && cmp(base + (j - gap) * sz, base + j * sz) > 0; j -= gap)
                        swap_bytes(base + (j - gap) * sz, base + j * sz, sz);
            return;
        }
        char *lo = base, *mid = base + (n / 2) * sz, *hi = base + (n - 1) * sz;
        if (cmp(mid, lo) < 0) swap_bytes(mid, lo, sz);
        if (cmp(hi, mid) < 0) { swap_bytes(hi, mid, sz); if (cmp(mid, lo) < 0) swap_bytes(mid, lo, sz); }
        swap_bytes(mid, base, sz);                   /* pivot at base */
        size_t i = 1, j = n - 1;
        for (;;) {
            while (i <= j && cmp(base + i * sz, base) < 0) i++;
            while (j >= i && cmp(base + j * sz, base) > 0) j--;
            if (i >= j) break;
            swap_bytes(base + i * sz, base + j * sz, sz);
            i++; j--;
        }
        swap_bytes(base, base + j * sz, sz);
        if (j < n - j - 1) { qsort_r(base, j, sz, cmp, depth); base += (j + 1) * sz; n -= j + 1; }
        else { qsort_r(base + (j + 1) * sz, n - j - 1, sz, cmp, depth); n = j; }
    }
    for (size_t i = 1; i < n; i++)
        for (size_t j = i; j && cmp(base + (j - 1) * sz, base + j * sz) > 0; j--)
            swap_bytes(base + (j - 1) * sz, base + j * sz, sz);
}

CRT void qsort(void *base, size_t n, size_t sz, cmp_fn cmp)
{
    if (n > 1 && sz) qsort_r(base, n, sz, cmp, 64);
}

CRT void *bsearch(const void *key, const void *base, size_t n, size_t sz, cmp_fn cmp)
{
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        const char *e = (const char *)base + mid * sz;
        int c = cmp(key, e);
        if (!c) return (void *)e;
        if (c < 0) hi = mid; else lo = mid + 1;
    }
    return NULL;
}

/* ---------------- misc ---------------- */

CRT int     abs(int v)      { return v < 0 ? -v : v; }
CRT long    labs(long v)    { return v < 0 ? -v : v; }
CRT int64_t _abs64(int64_t v) { return v < 0 ? -v : v; }

typedef struct { int quot, rem; } div_t;
typedef struct { long quot, rem; } ldiv_t;
CRT div_t  div(int a, int b)    { div_t r = { a / b, a % b }; return r; }
CRT ldiv_t ldiv(long a, long b) { ldiv_t r = { a / b, a % b }; return r; }

/* msvcrt's LCG: same sequence as Windows for a given seed */
CRT void srand(unsigned seed) { crt_td()->rand_state = seed; }
CRT int rand(void)
{
    crt_thread *t = crt_td();
    t->rand_state = t->rand_state * 214013u + 2531011u;
    return (int)((t->rand_state >> 16) & 0x7FFF);
}
