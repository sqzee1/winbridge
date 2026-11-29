/* crt.c - the few C runtime routines kernel32 itself needs (no CRT linked).
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "k32.h"

void *memcpy(void *d, const void *s, size_t n)
{
    uint8_t *p = d;
    const uint8_t *q = s;
    while (n--) *p++ = *q++;
    return d;
}

void *memset(void *d, int c, size_t n)
{
    uint8_t *p = d;
    while (n--) *p++ = (uint8_t)c;
    return d;
}

size_t strlen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
size_t wcslen(const WCHAR *s) { size_t n = 0; while (s[n]) n++; return n; }
