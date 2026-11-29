/* k32.h - internal header of WinBridge kernel32.dll.
 * kernel32 talks only to ntdll, exactly like on Windows.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef WB_K32_H
#define WB_K32_H

#include "wb/ntdllapi.h"
#include "wb/wintypes.h"

#define K32 __attribute__((used))   /* exported through kernel32.def */

static inline uint8_t *k32_teb(void)
{
    uint8_t *t;
    __asm__ volatile("mov %%gs:0x30, %0" : "=r"(t));
    return t;
}
static inline uint8_t *k32_peb(void)    { return *(uint8_t **)(k32_teb() + 0x60); }
static inline uint8_t *k32_params(void) { return *(uint8_t **)(k32_peb() + PEB_PROCESS_PARAMETERS); }
static inline HANDLE   k32_heap(void)   { return *(HANDLE *)(k32_peb() + PEB_PROCESS_HEAP_OFF); }

/* NTSTATUS -> SetLastError; returns FALSE for convenient `return fail(st);` */
static inline BOOL k32_fail(NTSTATUS st)
{
    RtlSetLastWin32Error(RtlNtStatusToDosError(st));
    return FALSE;
}

/* DWORD milliseconds -> NT timeout (NULL = infinite) */
static inline PLARGE_INTEGER k32_timeout(DWORD ms, LARGE_INTEGER *t)
{
    if (ms == INFINITE) return NULL;
    t->QuadPart = -(int64_t)ms * 10000;
    return t;
}

/* exports used across kernel32 files */
void    SetLastError(DWORD err);
HMODULE GetModuleHandleW(LPCWSTR name);
BOOL    WriteFile(HANDLE h, LPCVOID buf, DWORD len, LPDWORD written, LPVOID overlapped);

/* No CRT means no ___chkstk_ms: keep stack frames under 4 KiB. */

/* crt.c */
void  *memcpy(void *d, const void *s, size_t n);
void  *memset(void *d, int c, size_t n);
size_t strlen(const char *s);
size_t wcslen(const WCHAR *s);

/* UTF-8 (our CP_ACP) -> heap-allocated UTF-16; free with k32_free */
WCHAR *k32_a_to_w(const char *s);
char  *k32_w_to_a(const WCHAR *s);
void  *k32_alloc(SIZE_T n);
void   k32_free(void *p);

#endif
