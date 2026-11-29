/* testlib.h - tiny helpers for CRT-free Windows test programs.
 * Uses the real mingw <windows.h> on the calling side, so tests also check
 * that WinBridge's DLLs match the documented API from the outside.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef WB_TESTLIB_H
#define WB_TESTLIB_H

#include <windows.h>

/* the compiler may emit calls to these even with -ffreestanding */
#define TESTLIB_CRT \
    void *memset(void *d, int c, size_t n) { unsigned char *p = d; while (n--) *p++ = (unsigned char)c; return d; } \
    void *memcpy(void *d, const void *s, size_t n) { unsigned char *p = d; const unsigned char *q = s; while (n--) *p++ = *q++; return d; }

static inline size_t t_strlen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }

static inline void t_out(const char *s)
{
    DWORD w;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)t_strlen(s), &w, NULL);
}

static inline void t_out_u(unsigned long long v)
{
    char buf[24];
    int i = 23;
    buf[i] = 0;
    do { buf[--i] = (char)('0' + v % 10); v /= 10; } while (v);
    t_out(buf + i);
}

static int t_failures;

static inline void t_check(int ok, const char *what, unsigned long long got)
{
    t_out(ok ? "PASS  " : "FAIL  ");
    t_out(what);
    if (!ok) { t_out("  (got "); t_out_u(got); t_out(")"); t_failures++; }
    t_out("\n");
}

static inline void *t_teb(void)
{
    void *t;
    __asm__ volatile("mov %%gs:0x30, %0" : "=r"(t));
    return t;
}

/* Static TLS without a CRT: the same symbols mingw's tlssup.c provides.
 * GNU ld points the PE TLS directory at `_tls_used`. */
#define TESTLIB_TLS_DIRECTORY(callback_array) \
    __attribute__((section(".tls$AAA"))) char _tls_start = 0; \
    __attribute__((section(".tls$ZZZ"))) char _tls_end = 0; \
    ULONG _tls_index = 0; \
    __attribute__((used)) const IMAGE_TLS_DIRECTORY64 _tls_used = { \
        (ULONGLONG)(uintptr_t)&_tls_start, (ULONGLONG)(uintptr_t)&_tls_end, \
        (ULONGLONG)(uintptr_t)&_tls_index, (ULONGLONG)(uintptr_t)(callback_array), 0, 0 };

/* address of a TLS variable for the current thread */
#define TESTLIB_TLS_PTR(var) \
    ((__typeof__(&(var)))((char *)((void **)*(void **)((char *)t_teb() + 0x58))[_tls_index] + \
                          ((char *)&(var) - &_tls_start)))

#endif
