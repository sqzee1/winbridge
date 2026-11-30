/* str.c - CryptBinaryToString / CryptStringToBinary: base64 (with or
 * without PEM headers) and hex.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "c32.h"

#define CRYPT_STRING_BASE64HEADER        0
#define CRYPT_STRING_BASE64              1
#define CRYPT_STRING_BINARY              2
#define CRYPT_STRING_BASE64REQUESTHEADER 3
#define CRYPT_STRING_HEX                 4
#define CRYPT_STRING_HEXASCII            5
#define CRYPT_STRING_BASE64_ANY          6
#define CRYPT_STRING_ANY                 7
#define CRYPT_STRING_HEX_ANY             8
#define CRYPT_STRING_BASE64X509CRLHEADER 9
#define CRYPT_STRING_HEXADDR             10
#define CRYPT_STRING_HEXASCIIADDR        11
#define CRYPT_STRING_HEXRAW              12
#define CRYPT_STRING_NOCRLF              0x40000000
#define CRYPT_STRING_NOCR                0x80000000

static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static int b64_val(char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+' || c == '-') return 62;
    if (c == '/' || c == '_') return 63;
    return -1;
}

static int is_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

int b64_decode(const char *s, DWORD n, BYTE *out, DWORD *skip)
{
    DWORD i = 0, o = 0;
    while (i < n && is_space(s[i])) i++;
    if (skip) *skip = i;
    uint32_t acc = 0;
    int bits = 0, pad = 0;
    for (; i < n; i++) {
        char c = s[i];
        if (is_space(c)) continue;
        if (c == '=') { pad++; continue; }
        int v = b64_val(c);
        if (v < 0 || pad) return -1;
        acc = acc << 6 | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (out) out[o] = (BYTE)(acc >> bits);
            o++;
        }
    }
    if (pad > 2) return -1;
    return (int)o;
}

static int hex_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int hex_decode(const char *s, DWORD n, BYTE *out)
{
    DWORD o = 0;
    int hi = -1;
    for (DWORD i = 0; i < n; i++) {
        if (is_space(s[i])) { if (hi >= 0) return -1; continue; }
        int v = hex_val(s[i]);
        if (v < 0) return -1;
        if (hi < 0) hi = v;
        else { if (out) out[o] = (BYTE)(hi << 4 | v); o++; hi = -1; }
    }
    return hi >= 0 ? -1 : (int)o;
}

/* "-----BEGIN X-----\r\n...-----END X-----": the base64 between */
static int pem_body(const char *s, DWORD n, DWORD *start, DWORD *len)
{
    const char *b = NULL;
    for (DWORD i = 0; i + 10 <= n; i++) if (!memcmp(s + i, "-----BEGIN", 10)) { b = s + i; break; }
    if (!b) return 0;
    const char *p = b + 10, *end = s + n;
    while (p < end && *p != '\n') p++;
    if (p >= end) return 0;
    p++;
    const char *e = NULL;
    for (const char *q = p; q + 8 <= end; q++) if (!memcmp(q, "-----END", 8)) { e = q; break; }
    if (!e) return 0;
    *start = (DWORD)(p - s);
    *len = (DWORD)(e - p);
    return 1;
}

static BOOL to_binary(const char *s, DWORD n, DWORD fmt, BYTE *out, DWORD *cb, DWORD *skip, DWORD *used)
{
    int r = -1;
    DWORD sk = 0, actual = fmt;
    switch (fmt) {
    case CRYPT_STRING_BASE64HEADER:
    case CRYPT_STRING_BASE64REQUESTHEADER:
    case CRYPT_STRING_BASE64X509CRLHEADER: {
        DWORD st, ln;
        if (pem_body(s, n, &st, &ln) && (r = b64_decode(s + st, ln, NULL, NULL)) >= 0) sk = st;
        break;
    }
    case CRYPT_STRING_BASE64:
        r = b64_decode(s, n, NULL, NULL);
        break;
    case CRYPT_STRING_BINARY:
        r = (int)n;
        break;
    case CRYPT_STRING_HEX:
    case CRYPT_STRING_HEXRAW:
    case CRYPT_STRING_HEX_ANY:
        r = hex_decode(s, n, NULL);
        if (fmt == CRYPT_STRING_HEX_ANY) actual = CRYPT_STRING_HEX;
        break;
    case CRYPT_STRING_BASE64_ANY:
    case CRYPT_STRING_ANY: {
        DWORD st, ln;
        if (pem_body(s, n, &st, &ln) && (r = b64_decode(s + st, ln, NULL, NULL)) >= 0) { sk = st; actual = CRYPT_STRING_BASE64HEADER; }
        else if ((r = b64_decode(s, n, NULL, NULL)) >= 0) actual = CRYPT_STRING_BASE64;
        else if (fmt == CRYPT_STRING_ANY) { r = (int)n; actual = CRYPT_STRING_BINARY; }
        break;
    }
    default:
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (r < 0) { SetLastError(ERROR_INVALID_DATA); return FALSE; }
    if (skip) *skip = sk;
    if (used) *used = actual;
    if (!out) { *cb = (DWORD)r; return TRUE; }
    if (*cb < (DWORD)r) { *cb = (DWORD)r; SetLastError(ERROR_MORE_DATA); return FALSE; }
    *cb = (DWORD)r;
    if (actual == CRYPT_STRING_BINARY) memcpy(out, s, (DWORD)r);
    else if (actual == CRYPT_STRING_HEX || actual == CRYPT_STRING_HEXRAW) hex_decode(s, n, out);
    else {
        DWORD st = 0, ln = n;
        if (actual != CRYPT_STRING_BASE64) pem_body(s, n, &st, &ln);
        b64_decode(s + st, ln, out, NULL);
    }
    return TRUE;
}

EXPORT BOOL CryptStringToBinaryA(const char *s, DWORD n, DWORD fmt, BYTE *out, DWORD *cb, DWORD *skip, DWORD *used)
{
    if (!s || !cb) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    if (!n) n = (DWORD)strlen(s);
    return to_binary(s, n, fmt, out, cb, skip, used);
}

EXPORT BOOL CryptStringToBinaryW(const WCHAR *s, DWORD n, DWORD fmt, BYTE *out, DWORD *cb, DWORD *skip, DWORD *used)
{
    if (!s || !cb) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    if (!n) n = (DWORD)wcslen(s);
    char *a = heap_alloc(n + 1);
    if (!a) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return FALSE; }
    for (DWORD i = 0; i < n; i++) a[i] = s[i] < 0x80 ? (char)s[i] : '?';
    a[n] = 0;
    BOOL r = to_binary(a, n, fmt, out, cb, skip, used);
    heap_free(a);
    return r;
}

/* ---- to text ---- */
typedef struct { char *out; DWORD cap, at; } abuf;
static void ab_c(abuf *b, char c) { if (b->out && b->at < b->cap) b->out[b->at] = c; b->at++; }
static void ab_s(abuf *b, const char *s) { while (*s) ab_c(b, *s++); }

static void eol(abuf *b, DWORD flags)
{
    if (flags & CRYPT_STRING_NOCRLF) return;
    if (!(flags & CRYPT_STRING_NOCR)) ab_c(b, '\r');
    ab_c(b, '\n');
}

static void base64_lines(abuf *b, const BYTE *p, DWORD n, DWORD flags)
{
    DWORD col = 0;
    for (DWORD i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)p[i] << 16 | (i + 1 < n ? (uint32_t)p[i + 1] << 8 : 0) | (i + 2 < n ? p[i + 2] : 0);
        ab_c(b, b64[v >> 18 & 63]);
        ab_c(b, b64[v >> 12 & 63]);
        ab_c(b, i + 1 < n ? b64[v >> 6 & 63] : '=');
        ab_c(b, i + 2 < n ? b64[v & 63] : '=');
        if ((col += 4) == 64 && i + 3 < n) { eol(b, flags); col = 0; }
    }
    if (n) eol(b, flags);
}

static void hex_lines(abuf *b, const BYTE *p, DWORD n, DWORD fmt, DWORD flags)
{
    static const char hx[] = "0123456789abcdef";
    if (fmt == CRYPT_STRING_HEXRAW) {
        for (DWORD i = 0; i < n; i++) { ab_c(b, hx[p[i] >> 4]); ab_c(b, hx[p[i] & 15]); }
        eol(b, flags);
        return;
    }
    for (DWORD i = 0; i < n; i++) {
        if (i % 16) ab_s(b, i % 16 == 8 ? "  " : " ");
        ab_c(b, hx[p[i] >> 4]);
        ab_c(b, hx[p[i] & 15]);
        if (i % 16 == 15 || i + 1 == n) eol(b, flags);
    }
}

static BOOL to_string(const BYTE *p, DWORD n, DWORD flags, abuf *b)
{
    DWORD fmt = flags & 0xFFFF;
    const char *label = fmt == CRYPT_STRING_BASE64HEADER ? "CERTIFICATE"
                      : fmt == CRYPT_STRING_BASE64REQUESTHEADER ? "NEW CERTIFICATE REQUEST"
                      : fmt == CRYPT_STRING_BASE64X509CRLHEADER ? "X509 CRL" : NULL;
    switch (fmt) {
    case CRYPT_STRING_BASE64HEADER:
    case CRYPT_STRING_BASE64REQUESTHEADER:
    case CRYPT_STRING_BASE64X509CRLHEADER:
        ab_s(b, "-----BEGIN "); ab_s(b, label); ab_s(b, "-----"); eol(b, flags & CRYPT_STRING_NOCR);
        base64_lines(b, p, n, flags & CRYPT_STRING_NOCR);
        ab_s(b, "-----END "); ab_s(b, label); ab_s(b, "-----"); eol(b, flags);
        return TRUE;
    case CRYPT_STRING_BASE64:
        base64_lines(b, p, n, flags);
        return TRUE;
    case CRYPT_STRING_BINARY:
        for (DWORD i = 0; i < n; i++) ab_c(b, (char)p[i]);
        return TRUE;
    case CRYPT_STRING_HEX:
    case CRYPT_STRING_HEXRAW:
        hex_lines(b, p, n, fmt, flags);
        return TRUE;
    }
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
}

EXPORT BOOL CryptBinaryToStringA(const BYTE *p, DWORD n, DWORD flags, char *out, DWORD *cch)
{
    if (!p || !cch) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    abuf b = { NULL, 0, 0 };
    if (!to_string(p, n, flags, &b)) return FALSE;
    DWORD binary = (flags & 0xFFFF) == CRYPT_STRING_BINARY;
    DWORD need = b.at + !binary;
    if (!out) { *cch = need; return TRUE; }
    if (*cch < need) { *cch = need; SetLastError(ERROR_MORE_DATA); return FALSE; }
    b.out = out; b.cap = *cch; b.at = 0;
    to_string(p, n, flags, &b);
    if (!binary) out[b.at] = 0;
    *cch = b.at;
    return TRUE;
}

EXPORT BOOL CryptBinaryToStringW(const BYTE *p, DWORD n, DWORD flags, WCHAR *out, DWORD *cch)
{
    if (!p || !cch) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    if ((flags & 0xFFFF) == CRYPT_STRING_BINARY) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    abuf b = { NULL, 0, 0 };
    if (!to_string(p, n, flags, &b)) return FALSE;
    DWORD need = b.at + 1;
    if (!out) { *cch = need; return TRUE; }
    if (*cch < need) { *cch = need; SetLastError(ERROR_MORE_DATA); return FALSE; }
    char *a = heap_alloc(need);
    if (!a) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return FALSE; }
    b.out = a; b.cap = need; b.at = 0;
    to_string(p, n, flags, &b);
    for (DWORD i = 0; i < b.at; i++) out[i] = (BYTE)a[i];
    out[b.at] = 0;
    *cch = b.at;
    heap_free(a);
    return TRUE;
}
