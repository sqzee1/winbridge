/* version.c - GetVersion(Ex), VerifyVersionInfo.
 * Every program sees Windows 10 build 19045 (decision D8).
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "k32.h"

typedef struct {
    ULONG   dwOSVersionInfoSize, dwMajorVersion, dwMinorVersion, dwBuildNumber, dwPlatformId;
    WCHAR   szCSDVersion[128];
    USHORT  wServicePackMajor, wServicePackMinor, wSuiteMask;
    uint8_t wProductType, wReserved;
} OSVERSIONINFOEXW;

typedef struct {
    ULONG   dwOSVersionInfoSize, dwMajorVersion, dwMinorVersion, dwBuildNumber, dwPlatformId;
    char    szCSDVersion[128];
    USHORT  wServicePackMajor, wServicePackMinor, wSuiteMask;
    uint8_t wProductType, wReserved;
} OSVERSIONINFOEXA;

__declspec(dllimport) NTSTATUS RtlGetVersion(OSVERSIONINFOEXW *v);
__declspec(dllimport) NTSTATUS RtlVerifyVersionInfo(const OSVERSIONINFOEXW *v, ULONG type, uint64_t mask);

K32 BOOL GetVersionExW(OSVERSIONINFOEXW *v)
{
    ULONG size = v->dwOSVersionInfoSize;
    if (size != 276 && size != sizeof *v) { SetLastError(122 /* ERROR_INSUFFICIENT_BUFFER */); return FALSE; }
    OSVERSIONINFOEXW full;
    full.dwOSVersionInfoSize = sizeof full;
    RtlGetVersion(&full);
    memcpy(v, &full, size);
    v->dwOSVersionInfoSize = size;
    return TRUE;
}

K32 BOOL GetVersionExA(OSVERSIONINFOEXA *v)
{
    ULONG size = v->dwOSVersionInfoSize;
    if (size != 148 && size != sizeof *v) { SetLastError(122); return FALSE; }
    OSVERSIONINFOEXW w;
    w.dwOSVersionInfoSize = sizeof w;
    RtlGetVersion(&w);
    v->dwMajorVersion = w.dwMajorVersion;
    v->dwMinorVersion = w.dwMinorVersion;
    v->dwBuildNumber = w.dwBuildNumber;
    v->dwPlatformId = w.dwPlatformId;
    memset(v->szCSDVersion, 0, sizeof v->szCSDVersion);
    if (size == sizeof *v) {
        v->wServicePackMajor = w.wServicePackMajor;
        v->wServicePackMinor = w.wServicePackMinor;
        v->wSuiteMask = w.wSuiteMask;
        v->wProductType = w.wProductType;
        v->wReserved = 0;
    }
    return TRUE;
}

K32 DWORD GetVersion(void)
{
    OSVERSIONINFOEXW v;
    v.dwOSVersionInfoSize = sizeof v;
    RtlGetVersion(&v);
    return (v.dwBuildNumber << 16) | (v.dwMinorVersion << 8) | v.dwMajorVersion;
}

K32 BOOL VerifyVersionInfoW(OSVERSIONINFOEXW *v, DWORD type, uint64_t mask)
{
    NTSTATUS st = RtlVerifyVersionInfo(v, type, mask);
    return NT_SUCCESS(st) ? TRUE : k32_fail(st);
}

K32 BOOL VerifyVersionInfoA(OSVERSIONINFOEXA *a, DWORD type, uint64_t mask)
{
    OSVERSIONINFOEXW w;
    memset(&w, 0, sizeof w);
    w.dwOSVersionInfoSize = sizeof w;
    w.dwMajorVersion = a->dwMajorVersion;
    w.dwMinorVersion = a->dwMinorVersion;
    w.dwBuildNumber = a->dwBuildNumber;
    w.dwPlatformId = a->dwPlatformId;
    w.wServicePackMajor = a->wServicePackMajor;
    w.wServicePackMinor = a->wServicePackMinor;
    w.wSuiteMask = a->wSuiteMask;
    w.wProductType = a->wProductType;
    return VerifyVersionInfoW(&w, type, mask);
}
