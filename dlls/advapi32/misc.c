/* misc.c - GetUserName, the DLL entry and the C runtime bits advapi32
 * needs. Security/crypto APIs come later, driven by real programs.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "wb/ntdllapi.h"
#include "wb/wintypes.h"

#define ADV __attribute__((used))

__declspec(dllimport) DWORD GetEnvironmentVariableW(LPCWSTR, LPWSTR, DWORD);
__declspec(dllimport) void  SetLastError(DWORD);

void *memcpy(void *d, const void *s, size_t n) { uint8_t *p = d; const uint8_t *q = s; while (n--) *p++ = *q++; return d; }
void *memset(void *d, int c, size_t n) { uint8_t *p = d; while (n--) *p++ = (uint8_t)c; return d; }
size_t wcslen(const WCHAR *s) { size_t n = 0; while (s[n]) n++; return n; }

ADV BOOL GetUserNameW(LPWSTR buf, LPDWORD size)
{
    WCHAR tmp[256];
    DWORD n = GetEnvironmentVariableW(u"USERNAME", tmp, 256);
    if (!n || n >= 256) { memcpy(tmp, u"user", 10); n = 4; }
    if (*size < n + 1) { *size = n + 1; SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
    memcpy(buf, tmp, (n + 1) * 2);
    *size = n + 1;                                     /* includes the terminator, as on Windows */
    return TRUE;
}

ADV BOOL GetUserNameA(LPSTR buf, LPDWORD size)
{
    WCHAR w[256];
    DWORD n = 256;
    if (!GetUserNameW(w, &n)) return FALSE;
    ULONG bytes = 0;
    RtlUnicodeToUTF8N(NULL, 0, &bytes, w, n * 2);      /* n counts the NUL */
    if (*size < bytes) { *size = bytes; SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
    RtlUnicodeToUTF8N(buf, *size, &bytes, w, n * 2);
    *size = bytes;
    return TRUE;
}

int __stdcall DllMainCRTStartup(void *module, DWORD reason, void *reserved)
{
    (void)module; (void)reason; (void)reserved;
    return 1;
}
