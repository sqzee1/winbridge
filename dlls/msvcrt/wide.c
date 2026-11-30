/* wide.c - the wide-character stdio and collation functions a statically
 * linked libstdc++ pulls in (DXVK, phase 8b): _wfopen, fputwc/getwc,
 * wcsftime, strxfrm, wcsxfrm and wcscoll (the "C" locale: plain comparison).
 * Streams hold bytes; wide characters go in and out as UTF-8, the code page
 * the rest of this CRT uses for paths and text.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "crt.h"

__declspec(dllimport) int WideCharToMultiByte(UINT, DWORD, LPCWSTR, int, LPSTR, int, LPCSTR, LPBOOL);

#define WEOF ((unsigned short)0xFFFF)
#define CP_UTF8 65001

struct tm;
size_t strftime(char *s, size_t max, const char *fmt, const struct tm *tm);
int vfprintf(FILE *f, const char *fmt, va_list ap);
int64_t _lseeki64(int fd, int64_t off, int whence);
FILE *fopen(const char *name, const char *mode);
int fgetc(FILE *f);
int ungetc(int c, FILE *f);
int wcscmp(const WCHAR *a, const WCHAR *b);

/* a NUL-terminated UTF-8 copy on the heap */
static char *utf8(const WCHAR *w)
{
    if (!w) return NULL;
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    char *s = n > 0 ? malloc((size_t)n) : NULL;
    if (s) WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL);
    return s;
}

CRT FILE *_wfopen(const WCHAR *name, const WCHAR *mode)
{
    char *n = utf8(name), *m = utf8(mode);
    FILE *f = n && m ? fopen(n, m) : NULL;
    if (!n || !m) crt_set_errno(name && mode ? ENOMEM : EINVAL);
    free(n);
    free(m);
    return f;
}

CRT int _wfopen_s(FILE **out, const WCHAR *name, const WCHAR *mode)
{
    if (!out || !name || !mode) { crt_set_errno(EINVAL); return EINVAL; }
    *out = _wfopen(name, mode);
    return *out ? 0 : *_errno();
}

CRT int64_t _filelengthi64(int fd)
{
    int64_t here = _lseeki64(fd, 0, 1);
    if (here < 0) return -1;
    int64_t end = _lseeki64(fd, 0, 2);
    _lseeki64(fd, here, 0);
    return end;
}

/* one UTF-16 unit as UTF-8 (a lone surrogate goes out as three bytes) */
CRT unsigned short fputwc(unsigned short c, FILE *f)
{
    unsigned char b[3];
    int n;
    if (c < 0x80) { b[0] = (unsigned char)c; n = 1; }
    else if (c < 0x800) { b[0] = (unsigned char)(0xC0 | c >> 6); b[1] = (unsigned char)(0x80 | (c & 0x3F)); n = 2; }
    else {
        b[0] = (unsigned char)(0xE0 | c >> 12);
        b[1] = (unsigned char)(0x80 | ((c >> 6) & 0x3F));
        b[2] = (unsigned char)(0x80 | (c & 0x3F));
        n = 3;
    }
    return fwrite(b, 1, (size_t)n, f) == (size_t)n ? c : WEOF;
}

CRT unsigned short putwc(unsigned short c, FILE *f) { return fputwc(c, f); }

/* one character of the BMP from UTF-8 */
CRT unsigned short getwc(FILE *f)
{
    int c = fgetc(f);
    if (c == EOF) return WEOF;
    if (c < 0x80) return (unsigned short)c;
    int more = c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    unsigned v = (unsigned)c & (more == 2 ? 0x0F : 0x1F);
    while (more--) {
        int d = fgetc(f);
        if (d == EOF || (d & 0xC0) != 0x80) { crt_set_errno(EILSEQ); return WEOF; }
        v = v << 6 | ((unsigned)d & 0x3F);
    }
    return (unsigned short)v;
}

CRT unsigned short fgetwc(FILE *f) { return getwc(f); }

/* only an ASCII character can be pushed back: the stream holds one byte */
CRT unsigned short ungetwc(unsigned short c, FILE *f)
{
    if (c == WEOF || c >= 0x80) return WEOF;
    return ungetc(c, f) == EOF ? WEOF : c;
}

/* the format as UTF-8; arguments as for fprintf (%s takes a char string) */
CRT int fwprintf(FILE *f, const WCHAR *fmt, ...)
{
    char *s = utf8(fmt);
    if (!s) return -1;
    va_list ap;
    va_start(ap, fmt);
    int r = vfprintf(f, s, ap);
    va_end(ap);
    free(s);
    return r;
}

CRT size_t wcsftime(WCHAR *out, size_t max, const WCHAR *fmt, const struct tm *tm)
{
    char *f = utf8(fmt);
    char buf[512];
    size_t n = f ? strftime(buf, sizeof buf, f, tm) : 0;
    free(f);
    if (!n || !max) return 0;
    int w = MultiByteToWideChar(CP_UTF8, 0, buf, (int)n, out, (int)max - 1);
    if (w <= 0) return 0;
    out[w] = 0;
    return (size_t)w;
}

/* the "C" locale: the transformed string is the string */
CRT size_t strxfrm(char *dst, const char *src, size_t n)
{
    size_t len = strlen(src);
    if (dst && len < n) memcpy(dst, src, len + 1);
    return len;
}

CRT size_t wcsxfrm(WCHAR *dst, const WCHAR *src, size_t n)
{
    size_t len = wcslen(src);
    if (dst && len < n) memcpy(dst, src, (len + 1) * sizeof(WCHAR));
    return len;
}

CRT int wcscoll(const WCHAR *a, const WCHAR *b) { return wcscmp(a, b); }
