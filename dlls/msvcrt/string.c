/* string.c - <string.h> and <wchar.h> string routines, <ctype.h>.
 * "C" locale semantics (ASCII classification).
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "crt.h"

/* ---------------- memory ---------------- */

CRT void *memcpy(void *d, const void *s, size_t n)
{
    uint8_t *p = d;
    const uint8_t *q = s;
    while (n--) *p++ = *q++;
    return d;
}

CRT void *memmove(void *d, const void *s, size_t n)
{
    uint8_t *p = d;
    const uint8_t *q = s;
    if (p < q) while (n--) *p++ = *q++;
    else { p += n; q += n; while (n--) *--p = *--q; }
    return d;
}

CRT void *memset(void *d, int c, size_t n)
{
    uint8_t *p = d;
    while (n--) *p++ = (uint8_t)c;
    return d;
}

CRT int memcmp(const void *a, const void *b, size_t n)
{
    const uint8_t *p = a, *q = b;
    for (; n; n--, p++, q++) if (*p != *q) return *p < *q ? -1 : 1;
    return 0;
}

CRT void *memchr(const void *s, int c, size_t n)
{
    const uint8_t *p = s;
    for (; n; n--, p++) if (*p == (uint8_t)c) return (void *)p;
    return NULL;
}

/* ---------------- narrow strings ---------------- */

CRT size_t strlen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
CRT size_t strnlen(const char *s, size_t max) { size_t n = 0; while (n < max && s[n]) n++; return n; }

CRT int strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return (uint8_t)*a < (uint8_t)*b ? -1 : (uint8_t)*a > (uint8_t)*b;
}

CRT int strncmp(const char *a, const char *b, size_t n)
{
    for (; n; n--, a++, b++) {
        if (*a != *b) return (uint8_t)*a < (uint8_t)*b ? -1 : 1;
        if (!*a) break;
    }
    return 0;
}

static int lower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

CRT int _stricmp(const char *a, const char *b)
{
    while (*a && lower((uint8_t)*a) == lower((uint8_t)*b)) { a++; b++; }
    return lower((uint8_t)*a) - lower((uint8_t)*b);
}

CRT int _strnicmp(const char *a, const char *b, size_t n)
{
    for (; n; n--, a++, b++) {
        int x = lower((uint8_t)*a), y = lower((uint8_t)*b);
        if (x != y) return x - y;
        if (!x) break;
    }
    return 0;
}

CRT char *strcpy(char *d, const char *s) { char *r = d; while ((*d++ = *s++)) {} return r; }

CRT char *strncpy(char *d, const char *s, size_t n)
{
    size_t i = 0;
    for (; i < n && s[i]; i++) d[i] = s[i];
    for (; i < n; i++) d[i] = 0;
    return d;
}

CRT char *strcat(char *d, const char *s) { strcpy(d + strlen(d), s); return d; }

CRT char *strncat(char *d, const char *s, size_t n)
{
    char *p = d + strlen(d);
    while (n-- && *s) *p++ = *s++;
    *p = 0;
    return d;
}

CRT char *strchr(const char *s, int c)
{
    for (;; s++) {
        if (*s == (char)c) return (char *)s;
        if (!*s) return NULL;
    }
}

CRT char *strrchr(const char *s, int c)
{
    const char *r = NULL;
    for (;; s++) {
        if (*s == (char)c) r = s;
        if (!*s) return (char *)r;
    }
}

CRT char *strstr(const char *h, const char *n)
{
    size_t ln = strlen(n);
    if (!ln) return (char *)h;
    for (; *h; h++) if (*h == *n && !strncmp(h, n, ln)) return (char *)h;
    return NULL;
}

CRT size_t strspn(const char *s, const char *set)
{
    size_t n = 0;
    while (s[n] && strchr(set, s[n])) n++;
    return n;
}

CRT size_t strcspn(const char *s, const char *set)
{
    size_t n = 0;
    while (s[n] && !strchr(set, s[n])) n++;
    return n;
}

CRT char *strpbrk(const char *s, const char *set)
{
    s += strcspn(s, set);
    return *s ? (char *)s : NULL;
}

CRT char *strtok(char *s, const char *delim)
{
    crt_thread *t = crt_td();
    if (!s) s = t->strtok_next;
    if (!s) return NULL;
    s += strspn(s, delim);
    if (!*s) { t->strtok_next = NULL; return NULL; }
    char *end = s + strcspn(s, delim);
    if (*end) { *end = 0; t->strtok_next = end + 1; }
    else t->strtok_next = NULL;
    return s;
}

CRT char *_strdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *d = malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}

CRT char *_strlwr(char *s) { for (char *p = s; *p; p++) *p = (char)lower((uint8_t)*p); return s; }
CRT char *_strupr(char *s) { for (char *p = s; *p; p++) if (*p >= 'a' && *p <= 'z') *p -= 32; return s; }
CRT int   strcoll(const char *a, const char *b) { return strcmp(a, b); }

/* ---------------- wide strings ---------------- */

CRT size_t wcslen(const WCHAR *s) { size_t n = 0; while (s[n]) n++; return n; }

CRT int wcscmp(const WCHAR *a, const WCHAR *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a < *b ? -1 : *a > *b;
}

CRT int wcsncmp(const WCHAR *a, const WCHAR *b, size_t n)
{
    for (; n; n--, a++, b++) {
        if (*a != *b) return *a < *b ? -1 : 1;
        if (!*a) break;
    }
    return 0;
}

CRT int _wcsicmp(const WCHAR *a, const WCHAR *b)
{
    while (*a && lower(*a) == lower(*b)) { a++; b++; }
    return lower(*a) - lower(*b);
}

CRT int _wcsnicmp(const WCHAR *a, const WCHAR *b, size_t n)
{
    for (; n; n--, a++, b++) {
        if (lower(*a) != lower(*b)) return lower(*a) - lower(*b);
        if (!*a) break;
    }
    return 0;
}

CRT WCHAR *wcscpy(WCHAR *d, const WCHAR *s) { WCHAR *r = d; while ((*d++ = *s++)) {} return r; }

CRT WCHAR *wcsncpy(WCHAR *d, const WCHAR *s, size_t n)
{
    size_t i = 0;
    for (; i < n && s[i]; i++) d[i] = s[i];
    for (; i < n; i++) d[i] = 0;
    return d;
}

CRT WCHAR *wcscat(WCHAR *d, const WCHAR *s) { wcscpy(d + wcslen(d), s); return d; }

CRT WCHAR *wcschr(const WCHAR *s, WCHAR c)
{
    for (;; s++) {
        if (*s == c) return (WCHAR *)s;
        if (!*s) return NULL;
    }
}

CRT WCHAR *wcsrchr(const WCHAR *s, WCHAR c)
{
    const WCHAR *r = NULL;
    for (;; s++) {
        if (*s == c) r = s;
        if (!*s) return (WCHAR *)r;
    }
}

CRT WCHAR *wcsstr(const WCHAR *h, const WCHAR *n)
{
    size_t ln = wcslen(n);
    if (!ln) return (WCHAR *)h;
    for (; *h; h++) if (*h == *n && !wcsncmp(h, n, ln)) return (WCHAR *)h;
    return NULL;
}

CRT WCHAR *_wcsdup(const WCHAR *s)
{
    size_t n = (wcslen(s) + 1) * sizeof(WCHAR);
    WCHAR *d = malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}

/* ---------------- ctype ("C" locale) ---------------- */

#define C_UPPER 0x1
#define C_LOWER 0x2
#define C_DIGIT 0x4
#define C_SPACE 0x8
#define C_PUNCT 0x10
#define C_CNTRL 0x20
#define C_BLANK 0x40
#define C_HEX   0x80

static unsigned short ctype_table[257];   /* index -1 .. 255 */
static unsigned short *pctype = ctype_table + 1;
static int ctype_ready;

void crt_ctype_init(void);
void crt_ctype_init(void)
{
    if (ctype_ready) return;
    for (int c = 0; c < 256; c++) {
        unsigned short f = 0;
        if (c < 128) {
            if (c >= 'A' && c <= 'Z') f |= C_UPPER | 0x100;   /* 0x100: msvcrt's _ALPHA bit */
            if (c >= 'a' && c <= 'z') f |= C_LOWER | 0x100;
            if (c >= '0' && c <= '9') f |= C_DIGIT | C_HEX;
            if ((c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) f |= C_HEX;
            if (c == ' ' || (c >= 9 && c <= 13)) f |= C_SPACE;
            if (c == ' ') f |= C_BLANK;
            if (c < 32 || c == 127) f |= C_CNTRL;
            if (c > 32 && c < 127 && !(f & (C_UPPER | C_LOWER | C_DIGIT))) f |= C_PUNCT;
        }
        pctype[c] = f;
    }
    ctype_ready = 1;
}

static unsigned short ctype_of(int c)
{
    crt_ctype_init();
    return (c >= -1 && c < 256) ? pctype[c] : 0;
}

CRT unsigned short **__pctype_func(void) { crt_ctype_init(); return &pctype; }
CRT unsigned short *_pctype = ctype_table + 1;
CRT int _isctype(int c, int mask) { return ctype_of(c) & mask; }

CRT int isalpha(int c)  { return ctype_of(c) & (C_UPPER | C_LOWER); }
CRT int isupper(int c)  { return ctype_of(c) & C_UPPER; }
CRT int islower(int c)  { return ctype_of(c) & C_LOWER; }
CRT int isdigit(int c)  { return ctype_of(c) & C_DIGIT; }
CRT int isxdigit(int c) { return ctype_of(c) & C_HEX; }
CRT int isspace(int c)  { return ctype_of(c) & C_SPACE; }
CRT int ispunct(int c)  { return ctype_of(c) & C_PUNCT; }
CRT int iscntrl(int c)  { return ctype_of(c) & C_CNTRL; }
CRT int isalnum(int c)  { return ctype_of(c) & (C_UPPER | C_LOWER | C_DIGIT); }
CRT int isprint(int c)  { return (ctype_of(c) & (C_UPPER | C_LOWER | C_DIGIT | C_PUNCT)) || c == ' '; }
CRT int isgraph(int c)  { return ctype_of(c) & (C_UPPER | C_LOWER | C_DIGIT | C_PUNCT); }
CRT int toupper(int c)  { return (c >= 'a' && c <= 'z') ? c - 32 : c; }
CRT int tolower(int c)  { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }
CRT int __isascii(int c){ return (unsigned)c < 128; }
CRT int __toascii(int c){ return c & 0x7F; }

CRT int iswalpha(WCHAR c) { return c < 128 && isalpha(c); }
CRT int iswdigit(WCHAR c) { return c < 128 && isdigit(c); }
CRT int iswspace(WCHAR c) { return c < 128 ? isspace(c) != 0 : c == 0x3000 || c == 0xA0; }
CRT int iswupper(WCHAR c) { return c < 128 && isupper(c); }
CRT int iswlower(WCHAR c) { return c < 128 && islower(c); }
CRT int iswalnum(WCHAR c) { return c < 128 && isalnum(c); }
CRT int iswxdigit(WCHAR c){ return c < 128 && isxdigit(c); }
CRT int iswctype(WCHAR c, unsigned short mask) { return c < 128 ? (ctype_of(c) & mask) : 0; }
CRT WCHAR towupper(WCHAR c) { return (c >= 'a' && c <= 'z') ? (WCHAR)(c - 32) : c; }
CRT WCHAR towlower(WCHAR c) { return (c >= 'A' && c <= 'Z') ? (WCHAR)(c + 32) : c; }
