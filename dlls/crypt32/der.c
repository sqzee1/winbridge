/* der.c - the ASN.1 DER reader crypt32 needs, and X.500 names as text
 * (CertNameToStr formats).
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "c32.h"

int der_next(der *in, der_el *e)
{
    if (in->n < 2) return 0;
    const BYTE *p = in->p;
    DWORD left = in->n;
    BYTE tag = p[0];
    if ((tag & 0x1F) == 0x1F) return 0;                      /* high tag numbers: not in X.509 */
    DWORD len, hdr;
    if (p[1] < 0x80) { len = p[1]; hdr = 2; }
    else {
        DWORD k = p[1] & 0x7F;
        if (k == 0 || k > 4 || left < 2 + k) return 0;      /* indefinite length is BER, not DER */
        len = 0;
        for (DWORD i = 0; i < k; i++) len = len << 8 | p[2 + i];
        hdr = 2 + k;
    }
    if (len > left - hdr) return 0;
    e->tag = tag;
    e->all.p = p;
    e->all.n = hdr + len;
    e->val.p = p + hdr;
    e->val.n = len;
    in->p += hdr + len;
    in->n -= hdr + len;
    return 1;
}

int der_expect(der *in, BYTE tag, der_el *e)
{
    der save = *in;
    if (!der_next(in, e) || e->tag != tag) { *in = save; return 0; }
    return 1;
}

static int put_num(char *out, DWORD cap, DWORD at, uint64_t v)
{
    char tmp[24];
    int n = 0;
    do { tmp[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    if (at + n + 1 > cap) return -1;
    while (n) out[at++] = tmp[--n];
    out[at] = 0;
    return (int)at;
}

int der_oid_str(der v, char *out, DWORD cap)
{
    if (!v.n || !cap) return -1;
    int at = 0;
    uint64_t acc = 0;
    int first = 1;
    for (DWORD i = 0; i < v.n; i++) {
        acc = acc << 7 | (v.p[i] & 0x7F);
        if (v.p[i] & 0x80) continue;
        if (first) {
            uint64_t a = acc < 40 ? 0 : acc < 80 ? 1 : 2;
            if ((at = put_num(out, cap, 0, a)) < 0) return -1;
            out[at++] = '.';
            if ((at = put_num(out, cap, at, acc - a * 40)) < 0) return -1;
            first = 0;
        } else {
            if ((DWORD)at + 2 > cap) return -1;
            out[at++] = '.';
            if ((at = put_num(out, cap, at, acc)) < 0) return -1;
        }
        acc = 0;
    }
    return at;
}

int der_oid_enc(const char *s, BYTE *out, DWORD cap)
{
    uint64_t arc[64];
    int n = 0;
    while (*s && n < 64) {
        uint64_t v = 0;
        if (*s < '0' || *s > '9') return -1;
        while (*s >= '0' && *s <= '9') v = v * 10 + (uint64_t)(*s++ - '0');
        arc[n++] = v;
        if (*s == '.') s++;
        else if (*s) return -1;
    }
    if (n < 2) return -1;
    DWORD at = 0;
    for (int i = 1; i < n; i++) {
        uint64_t v = i == 1 ? arc[0] * 40 + arc[1] : arc[i];
        BYTE tmp[10];
        int k = 0;
        do { tmp[k++] = (BYTE)(v & 0x7F); v >>= 7; } while (v);
        if (at + k > cap) return -1;
        while (k) { k--; out[at++] = (BYTE)(tmp[k] | (k ? 0x80 : 0)); }
    }
    return (int)at;
}

static int digits(const BYTE *p, int n)
{
    int v = 0;
    for (int i = 0; i < n; i++) {
        if (p[i] < '0' || p[i] > '9') return -1;
        v = v * 10 + (p[i] - '0');
    }
    return v;
}

int der_time(const der_el *e, FILETIME *ft)
{
    const BYTE *p = e->val.p;
    DWORD n = e->val.n;
    int y;
    if (e->tag == 0x17) {                                    /* UTCTime YYMMDDHHMM[SS]Z */
        if (n < 11) return 0;
        y = digits(p, 2);
        if (y < 0) return 0;
        y += y < 50 ? 2000 : 1900;
        p += 2; n -= 2;
    } else if (e->tag == 0x18) {                             /* GeneralizedTime YYYYMMDDHHMMSS[.f]Z */
        if (n < 13) return 0;
        y = digits(p, 4);
        p += 4; n -= 4;
    } else return 0;
    int mo = digits(p, 2), d = digits(p + 2, 2), h = digits(p + 4, 2), mi = digits(p + 6, 2), s = 0;
    if (n >= 11 && p[8] >= '0' && p[8] <= '9') s = digits(p + 8, 2);
    if (y < 1601 || mo < 1 || mo > 12 || d < 1 || d > 31 || h < 0 || h > 23 || mi < 0 || mi > 59 || s < 0 || s > 60) return 0;
    /* days from 1601-01-01 */
    int64_t yy = y - (mo <= 2), m = mo <= 2 ? mo + 9 : mo - 3;
    int64_t era = yy / 400, yoe = yy - era * 400;
    int64_t doy = (153 * m + 2) / 5 + d - 1, doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days = era * 146097 + doe - 584694;              /* 584694 = days from 0000-03-01 to 1601-01-01 */
    uint64_t t = (uint64_t)(((days * 24 + h) * 60 + mi) * 60 + s) * 10000000ull;
    ft->dwLowDateTime = (DWORD)t;
    ft->dwHighDateTime = (DWORD)(t >> 32);
    return 1;
}

static DWORD put_w(WCHAR *out, DWORD cap, DWORD at, DWORD c)
{
    if (c >= 0x10000) {
        c -= 0x10000;
        if (out && at + 1 < cap) { out[at] = (WCHAR)(0xD800 | (c >> 10)); out[at + 1] = (WCHAR)(0xDC00 | (c & 0x3FF)); }
        return at + 2;
    }
    if (out && at < cap) out[at] = (WCHAR)c;
    return at + 1;
}

int der_string(const der_el *e, WCHAR *out, DWORD cap)
{
    const BYTE *p = e->val.p;
    DWORD n = e->val.n, at = 0;
    switch (e->tag) {
    case 0x1E:                                               /* BMPString, UCS-2 big endian */
        for (DWORD i = 0; i + 1 < n; i += 2) at = put_w(out, cap, at, (DWORD)p[i] << 8 | p[i + 1]);
        break;
    case 0x1C:                                               /* UniversalString, UCS-4 big endian */
        for (DWORD i = 0; i + 3 < n; i += 4) at = put_w(out, cap, at, (DWORD)p[i] << 24 | (DWORD)p[i + 1] << 16 | (DWORD)p[i + 2] << 8 | p[i + 3]);
        break;
    case 0x0C:                                               /* UTF8String */
        for (DWORD i = 0; i < n;) {
            DWORD c = p[i], k = c < 0x80 ? 0 : c < 0xE0 ? 1 : c < 0xF0 ? 2 : 3;
            c &= k == 0 ? 0x7F : k == 1 ? 0x1F : k == 2 ? 0x0F : 0x07;
            i++;
            for (DWORD j = 0; j < k && i < n; j++, i++) c = c << 6 | (p[i] & 0x3F);
            at = put_w(out, cap, at, c);
        }
        break;
    default:                                                 /* Printable, IA5, T61 (as Latin-1), Numeric, Visible */
        for (DWORD i = 0; i < n; i++) at = put_w(out, cap, at, p[i]);
        break;
    }
    if (out && cap) out[at < cap ? at : cap - 1] = 0;
    return (int)at;
}

/* ---- names ---- */
static const struct { const char *oid; const char *key; } x500[] = {
    { "2.5.4.3", "CN" }, { "2.5.4.6", "C" }, { "2.5.4.7", "L" }, { "2.5.4.8", "S" },
    { "2.5.4.10", "O" }, { "2.5.4.11", "OU" }, { "2.5.4.9", "STREET" }, { "2.5.4.12", "T" },
    { "2.5.4.42", "G" }, { "2.5.4.4", "SN" }, { "2.5.4.43", "I" }, { "2.5.4.5", "SERIALNUMBER" },
    { "2.5.4.46", "dnQualifier" }, { "1.2.840.113549.1.9.1", "E" },
    { "0.9.2342.19200300.100.1.25", "DC" }, { "2.5.4.17", "PostalCode" }, { "2.5.4.65", "Pseudonym" },
};

#define CERT_SIMPLE_NAME_STR         1
#define CERT_OID_NAME_STR            2
#define CERT_X500_NAME_STR           3
#define CERT_NAME_STR_SEMICOLON_FLAG 0x40000000
#define CERT_NAME_STR_NO_PLUS_FLAG   0x20000000
#define CERT_NAME_STR_NO_QUOTING_FLAG 0x10000000
#define CERT_NAME_STR_CRLF_FLAG      0x08000000
#define CERT_NAME_STR_COMMA_FLAG     0x04000000
#define CERT_NAME_STR_REVERSE_FLAG   0x02000000

typedef struct { WCHAR *out; DWORD cap, at; } wbuf;

static void wb_ch(wbuf *b, WCHAR c) { if (b->out && b->at < b->cap) b->out[b->at] = c; b->at++; }
static void wb_a(wbuf *b, const char *s) { while (*s) wb_ch(b, (WCHAR)(BYTE)*s++); }

static int needs_quote(const WCHAR *v, int n)
{
    if (!n) return 1;
    if (v[0] == ' ' || v[n - 1] == ' ') return 1;
    for (int i = 0; i < n; i++)
        switch (v[i]) { case ',': case '+': case '=': case '"': case '\n': case '<': case '>': case '#': case ';': return 1; }
    return 0;
}

/* the RDNs of a Name, in encoded order */
static int name_rdns(const CERT_NAME_BLOB *name, der *rdns, DWORD *count)
{
    der in = { name->pbData, name->cbData };
    der_el seq;
    if (!der_expect(&in, 0x30, &seq)) return 0;
    *rdns = seq.val;
    der walk = seq.val;
    der_el e;
    DWORD n = 0;
    while (der_next(&walk, &e)) n++;
    *count = n;
    return 1;
}

static void rdn_at(der rdns, DWORD idx, der_el *set)
{
    for (DWORD i = 0; i <= idx; i++) der_next(&rdns, set);
}

DWORD name_to_str(const CERT_NAME_BLOB *name, DWORD type, WCHAR *out, DWORD cap)
{
    wbuf b = { out, cap, 0 };
    der rdns;
    DWORD count = 0;
    if (name && name->cbData && name_rdns(name, &rdns, &count)) {
        DWORD fmt = type & 0xFF;
        const char *sep = type & CERT_NAME_STR_SEMICOLON_FLAG ? "; " : type & CERT_NAME_STR_CRLF_FLAG ? "\r\n" : ", ";
        for (DWORD k = 0; k < count; k++) {
            der_el set;
            rdn_at(rdns, type & CERT_NAME_STR_REVERSE_FLAG ? count - 1 - k : k, &set);
            if (k) wb_a(&b, sep);
            der attrs = set.val;
            der_el atv;
            int first = 1;
            while (der_next(&attrs, &atv)) {
                if (!first) wb_a(&b, type & CERT_NAME_STR_NO_PLUS_FLAG ? " " : " + ");
                first = 0;
                der in = atv.val;
                der_el oid, val;
                if (!der_expect(&in, 0x06, &oid) || !der_next(&in, &val)) continue;
                char os[64];
                if (der_oid_str(oid.val, os, sizeof os) < 0) os[0] = 0;
                if (fmt != CERT_SIMPLE_NAME_STR) {
                    const char *key = NULL;
                    if (fmt == CERT_X500_NAME_STR)
                        for (unsigned i = 0; i < sizeof x500 / sizeof *x500; i++) if (!c32_strcmp(x500[i].oid, os)) key = x500[i].key;
                    if (key) wb_a(&b, key);
                    else { if (fmt == CERT_X500_NAME_STR) wb_a(&b, "OID."); wb_a(&b, os); }
                    wb_ch(&b, '=');
                }
                WCHAR tmp[512];
                int n = der_string(&val, tmp, 512);
                if (n > 511) n = 511;
                int q = !(type & CERT_NAME_STR_NO_QUOTING_FLAG) && needs_quote(tmp, n);
                if (q) wb_ch(&b, '"');
                for (int i = 0; i < n; i++) {
                    if (q && tmp[i] == '"') wb_ch(&b, '"');
                    wb_ch(&b, tmp[i]);
                }
                if (q) wb_ch(&b, '"');
            }
        }
    }
    wb_ch(&b, 0);
    if (out && cap && b.at > cap) out[cap - 1] = 0;
    return b.at;
}

int name_attr(const CERT_NAME_BLOB *name, const char *oid, WCHAR *out, DWORD cap)
{
    der rdns;
    DWORD count;
    if (!name || !name->cbData || !name_rdns(name, &rdns, &count)) return -1;
    /* the first occurrence, as CertFindRDNAttr */
    der walk = rdns;
    der_el set;
    while (der_next(&walk, &set)) {
        der attrs = set.val;
        der_el atv;
        while (der_next(&attrs, &atv)) {
            der in = atv.val;
            der_el o, val;
            char os[64];
            if (!der_expect(&in, 0x06, &o) || !der_next(&in, &val)) continue;
            if (der_oid_str(o.val, os, sizeof os) < 0 || c32_strcmp(os, oid)) continue;
            return der_string(&val, out, cap);
        }
    }
    return -1;
}
