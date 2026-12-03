/* io.c - standard handles, ReadFile/WriteFile, console output, strings.
 * CP_ACP is UTF-8 in WinBridge (like Windows with the UTF-8 beta option).
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "k32.h"

static unsigned std_offset(DWORD which)
{
    switch (which) {
    case STD_INPUT_HANDLE:  return PARAMS_STANDARD_INPUT;
    case STD_OUTPUT_HANDLE: return PARAMS_STANDARD_OUTPUT;
    case STD_ERROR_HANDLE:  return PARAMS_STANDARD_ERROR;
    default:                return 0;
    }
}

K32 HANDLE GetStdHandle(DWORD which)
{
    unsigned off = std_offset(which);
    if (!off) { SetLastError(ERROR_INVALID_HANDLE); return INVALID_HANDLE_VALUE; }
    return *(HANDLE *)(k32_params() + off);
}

K32 BOOL SetStdHandle(DWORD which, HANDLE h)
{
    unsigned off = std_offset(which);
    if (!off) { SetLastError(ERROR_INVALID_HANDLE); return FALSE; }
    *(HANDLE *)(k32_params() + off) = h;
    return TRUE;
}

K32 BOOL WriteFile(HANDLE h, LPCVOID buf, DWORD len, LPDWORD written, LPVOID overlapped)
{
    if (written) *written = 0;
    if (overlapped) return k32_overlapped_io(h, (void *)buf, len, written, overlapped, 1);   /* iocp.c */
    IO_STATUS_BLOCK iosb = { { 0 }, 0 };
    NTSTATUS st = NtWriteFile(h, NULL, NULL, NULL, &iosb, (PVOID)buf, len, NULL, NULL);
    if (written) *written = (DWORD)iosb.Information;
    return NT_SUCCESS(st) ? TRUE : k32_fail(st);
}

K32 BOOL ReadFile(HANDLE h, LPVOID buf, DWORD len, LPDWORD got, LPVOID overlapped)
{
    if (got) *got = 0;
    if (overlapped) return k32_overlapped_io(h, buf, len, got, overlapped, 0);
    IO_STATUS_BLOCK iosb = { { 0 }, 0 };
    NTSTATUS st = NtReadFile(h, NULL, NULL, NULL, &iosb, buf, len, NULL, NULL);
    if (st == STATUS_END_OF_FILE) return TRUE;      /* Windows: EOF = success with 0 bytes */
    if (got) *got = (DWORD)iosb.Information;
    return NT_SUCCESS(st) ? TRUE : k32_fail(st);
}

/* Console = the std stream; text goes out as UTF-8. */
K32 BOOL WriteConsoleA(HANDLE h, LPCVOID buf, DWORD n, LPDWORD written, LPVOID reserved)
{
    (void)reserved;
    return WriteFile(h, buf, n, written, NULL);
}

K32 BOOL WriteConsoleW(HANDLE h, LPCVOID buf, DWORD n, LPDWORD written, LPVOID reserved)
{
    (void)reserved;
    char tmp[2048];
    DWORD done = 0;
    const WCHAR *w = buf;
    while (done < n) {
        DWORD chunk = n - done > 500 ? 500 : n - done;     /* 500 UTF-16 units <= 2000 bytes */
        if (chunk < n - done && w[done + chunk - 1] >= 0xD800 && w[done + chunk - 1] < 0xDC00)
            chunk--;                                       /* don't split a surrogate pair */
        ULONG bytes = 0;
        RtlUnicodeToUTF8N(tmp, sizeof tmp, &bytes, w + done, chunk * 2);
        if (!WriteFile(h, tmp, bytes, NULL, NULL)) return FALSE;
        done += chunk;
    }
    if (written) *written = n;
    return TRUE;
}

/* ---------------- strings ---------------- */

K32 int lstrlenA(LPCSTR s)  { return s ? (int)strlen(s) : 0; }
K32 int lstrlenW(LPCWSTR s) { return s ? (int)wcslen(s) : 0; }

/* lstrcmp* compare by locale on Windows; "C"-like ordering here (ASCII, case folding for -i) */
static int fold_a(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

K32 int lstrcmpA(LPCSTR a, LPCSTR b)
{
    if (!a || !b) return a == b ? 0 : a ? 1 : -1;          /* NULL sorts first */
    while (*a && *a == *b) { a++; b++; }
    return (uint8_t)*a < (uint8_t)*b ? -1 : (uint8_t)*a > (uint8_t)*b;
}

K32 int lstrcmpiA(LPCSTR a, LPCSTR b)
{
    if (!a || !b) return a == b ? 0 : a ? 1 : -1;          /* NULL sorts first */
    while (*a && fold_a((uint8_t)*a) == fold_a((uint8_t)*b)) { a++; b++; }
    int x = fold_a((uint8_t)*a), y = fold_a((uint8_t)*b);
    return x < y ? -1 : x > y;
}

K32 int lstrcmpW(LPCWSTR a, LPCWSTR b)
{
    if (!a || !b) return a == b ? 0 : a ? 1 : -1;          /* NULL sorts first */
    while (*a && *a == *b) { a++; b++; }
    return *a < *b ? -1 : *a > *b;
}

K32 int lstrcmpiW(LPCWSTR a, LPCWSTR b)
{
    if (!a || !b) return a == b ? 0 : a ? 1 : -1;          /* NULL sorts first */
    while (*a && fold_a(*a) == fold_a(*b)) { a++; b++; }
    int x = fold_a(*a), y = fold_a(*b);
    return x < y ? -1 : x > y;
}

K32 LPSTR  lstrcpyA(LPSTR d, LPCSTR s)   { LPSTR r = d; while ((*d++ = *s++)) {} return r; }
K32 LPWSTR lstrcpyW(LPWSTR d, LPCWSTR s) { LPWSTR r = d; while ((*d++ = *s++)) {} return r; }
K32 LPSTR  lstrcatA(LPSTR d, LPCSTR s)   { lstrcpyA(d + strlen(d), s); return d; }
K32 LPWSTR lstrcatW(LPWSTR d, LPCWSTR s) { lstrcpyW(d + wcslen(d), s); return d; }

K32 LPSTR lstrcpynA(LPSTR d, LPCSTR s, int n)
{
    int i = 0;
    for (; i < n - 1 && s[i]; i++) d[i] = s[i];
    if (n > 0) d[i] = 0;
    return d;
}

K32 LPWSTR lstrcpynW(LPWSTR d, LPCWSTR s, int n)
{
    int i = 0;
    for (; i < n - 1 && s[i]; i++) d[i] = s[i];
    if (n > 0) d[i] = 0;
    return d;
}

K32 UINT GetACP(void)   { return CP_UTF8; }
K32 UINT GetOEMCP(void) { return CP_UTF8; }

/* Only UTF-8 (and ACP/OEMCP, which are UTF-8 here). len -1 = NUL-terminated input. */
K32 int MultiByteToWideChar(UINT cp, DWORD flags, LPCSTR src, int len, LPWSTR dst, int cap)
{
    (void)flags;
    if (cp != CP_UTF8 && cp != CP_ACP && cp != CP_OEMCP) { SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    if (!src || len == 0 || cap < 0) { SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    ULONG srclen = len < 0 ? (ULONG)strlen(src) + 1 : (ULONG)len;
    ULONG bytes = 0;
    NTSTATUS st = RtlUTF8ToUnicodeN(cap ? dst : NULL, (ULONG)cap * 2, &bytes, src, srclen);
    if (st == STATUS_BUFFER_TOO_SMALL) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; }
    return (int)(bytes / 2);
}

K32 int WideCharToMultiByte(UINT cp, DWORD flags, LPCWSTR src, int len, LPSTR dst, int cap,
                            LPCSTR defchar, LPBOOL used_default)
{
    (void)flags; (void)defchar;
    if (used_default) *used_default = FALSE;
    if (cp != CP_UTF8 && cp != CP_ACP && cp != CP_OEMCP) { SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    if (!src || len == 0 || cap < 0) { SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    ULONG srclen = len < 0 ? (ULONG)wcslen(src) + 1 : (ULONG)len;
    ULONG bytes = 0;
    NTSTATUS st = RtlUnicodeToUTF8N(cap ? dst : NULL, (ULONG)cap, &bytes, src, srclen * 2);
    if (st == STATUS_BUFFER_TOO_SMALL) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; }
    return (int)bytes;
}

WCHAR *k32_a_to_w(const char *s)
{
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    WCHAR *w = n > 0 ? k32_alloc((SIZE_T)n * 2) : NULL;
    if (w) MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    return w;
}

char *k32_w_to_a(const WCHAR *s)
{
    int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, NULL, 0, NULL, NULL);
    char *a = n > 0 ? k32_alloc((SIZE_T)n) : NULL;
    if (a) WideCharToMultiByte(CP_UTF8, 0, s, -1, a, n, NULL, NULL);
    return a;
}

/* DLL entry */
void k32_fls_thread_detach(void);   /* locks.c */

K32 int __stdcall DllMainCRTStartup(void *module, DWORD reason, void *reserved)
{
    (void)module; (void)reserved;
    if (reason == 3 /* DLL_THREAD_DETACH */) k32_fls_thread_detach();
    return 1;
}
