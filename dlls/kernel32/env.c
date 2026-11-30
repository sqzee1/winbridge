/* env.c - environment variables.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "k32.h"

#define ERROR_ENVVAR_NOT_FOUND 203

K32 DWORD GetEnvironmentVariableW(LPCWSTR name, LPWSTR buf, DWORD size)
{
    UNICODE_STRING n, v;
    RtlInitUnicodeString(&n, name);
    v.Buffer = buf;
    v.Length = 0;
    v.MaximumLength = (USHORT)(size * 2 > 0xFFFE ? 0xFFFE : size * 2);
    NTSTATUS st = RtlQueryEnvironmentVariable_U(NULL, &n, &v);
    if (st == STATUS_BUFFER_TOO_SMALL) return v.Length / 2 + 1;     /* required, with NUL */
    if (!NT_SUCCESS(st)) { SetLastError(ERROR_ENVVAR_NOT_FOUND); return 0; }
    SetLastError(ERROR_SUCCESS);
    return v.Length / 2;
}

K32 DWORD GetEnvironmentVariableA(LPCSTR name, LPSTR buf, DWORD size)
{
    WCHAR *wn = k32_a_to_w(name);
    WCHAR *w = k32_alloc(32767 * 2);
    char *tmp = k32_alloc(32767 * 3);
    DWORD r = 0;
    if (wn && w && tmp) {
        DWORD n = GetEnvironmentVariableW(wn, w, 32767);
        if (n && n < 32767) {
            int bytes = WideCharToMultiByte(CP_UTF8, 0, w, (int)n, tmp, 32767 * 3, NULL, NULL);
            if ((DWORD)bytes + 1 > size) r = (DWORD)bytes + 1;
            else { memcpy(buf, tmp, (size_t)bytes); buf[bytes] = 0; r = (DWORD)bytes; }
        }
    }
    k32_free(wn);
    k32_free(w);
    k32_free(tmp);
    return r;
}

K32 BOOL SetEnvironmentVariableW(LPCWSTR name, LPCWSTR value)
{
    UNICODE_STRING n, v;
    RtlInitUnicodeString(&n, name);
    if (value) RtlInitUnicodeString(&v, value);
    NTSTATUS st = RtlSetEnvironmentVariable(NULL, &n, value ? &v : NULL);
    return NT_SUCCESS(st) ? TRUE : k32_fail(st);
}

K32 BOOL SetEnvironmentVariableA(LPCSTR name, LPCSTR value)
{
    WCHAR *wn = k32_a_to_w(name), *wv = value ? k32_a_to_w(value) : NULL;
    BOOL r = wn && (!value || wv) && SetEnvironmentVariableW(wn, wv);
    k32_free(wn);
    k32_free(wv);
    return r;
}

static size_t block_chars(const WCHAR *b)
{
    const WCHAR *p = b;
    while (*p) p += wcslen(p) + 1;
    return (size_t)(p - b) + 1;
}

K32 LPWSTR GetEnvironmentStringsW(void)
{
    RtlAcquirePebLock();
    const WCHAR *blk = *(WCHAR **)(k32_params() + PARAMS_ENVIRONMENT);
    size_t n = block_chars(blk);
    WCHAR *copy = k32_alloc(n * 2);
    if (copy) memcpy(copy, blk, n * 2);
    RtlReleasePebLock();
    return copy;
}

K32 LPSTR GetEnvironmentStringsA(void)
{
    WCHAR *w = GetEnvironmentStringsW();
    if (!w) return NULL;
    size_t n = block_chars(w);
    int bytes = WideCharToMultiByte(CP_UTF8, 0, w, (int)n, NULL, 0, NULL, NULL);
    char *a = k32_alloc((SIZE_T)bytes);
    if (a) WideCharToMultiByte(CP_UTF8, 0, w, (int)n, a, bytes, NULL, NULL);
    k32_free(w);
    return a;
}

K32 BOOL FreeEnvironmentStringsW(LPWSTR p) { k32_free(p); return TRUE; }
K32 BOOL FreeEnvironmentStringsA(LPSTR p)  { k32_free(p); return TRUE; }

K32 DWORD ExpandEnvironmentStringsW(LPCWSTR src, LPWSTR dst, DWORD size)
{
    UNICODE_STRING s, d;
    RtlInitUnicodeString(&s, src);
    d.Buffer = dst;
    d.Length = 0;
    d.MaximumLength = (USHORT)(size * 2 > 0xFFFE ? 0xFFFE : size * 2);
    ULONG len = 0;
    NTSTATUS st = RtlExpandEnvironmentStrings_U(NULL, &s, dst ? &d : NULL, &len);
    if (!NT_SUCCESS(st) && st != STATUS_BUFFER_TOO_SMALL) { k32_fail(st); return 0; }
    return len / 2;                                   /* chars including NUL, also when too small */
}

K32 DWORD ExpandEnvironmentStringsA(LPCSTR src, LPSTR dst, DWORD size)
{
    WCHAR *ws = k32_a_to_w(src);
    WCHAR *w = k32_alloc(32767 * 2);
    char *tmp = k32_alloc(32767 * 3);
    DWORD r = 0;
    if (ws && w && tmp) {
        DWORD n = ExpandEnvironmentStringsW(ws, w, 32767);
        if (n && n <= 32767) {
            int bytes = WideCharToMultiByte(CP_UTF8, 0, w, (int)n, tmp, 32767 * 3, NULL, NULL);
            if ((DWORD)bytes <= size && dst) memcpy(dst, tmp, (size_t)bytes);
            r = (DWORD)bytes;
        }
    }
    k32_free(ws);
    k32_free(w);
    k32_free(tmp);
    return r;
}

K32 BOOL GetComputerNameW(LPWSTR buf, LPDWORD size)
{
    WCHAR tmp[64];
    DWORD n = GetEnvironmentVariableW(u"COMPUTERNAME", tmp, 64);
    if (!n || n >= 64) { memcpy(tmp, u"WINBRIDGE", 20); n = 9; }
    if (*size < n + 1) { *size = n + 1; SetLastError(111 /* ERROR_BUFFER_OVERFLOW */); return FALSE; }
    memcpy(buf, tmp, (n + 1) * 2);
    *size = n;
    return TRUE;
}

K32 BOOL GetComputerNameA(LPSTR buf, LPDWORD size)
{
    WCHAR w[64];
    DWORD n = 64;
    if (!GetComputerNameW(w, &n)) return FALSE;
    if (*size < n + 1) { *size = n + 1; SetLastError(111); return FALSE; }
    for (DWORD i = 0; i <= n; i++) buf[i] = (char)w[i];
    *size = n;
    return TRUE;
}
