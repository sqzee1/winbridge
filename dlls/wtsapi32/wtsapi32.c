/* wtsapi32.c - terminal services: one local console session, id 1.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "wb/minidll.h"

IMPORT BOOL GetComputerNameW(LPWSTR, LPDWORD);

#define ERROR_INVALID_PARAMETER 87
#define ERROR_NOT_SUPPORTED     50
#define LMEM_FIXED 0

enum { WTSInitialProgram, WTSApplicationName, WTSWorkingDirectory, WTSOEMId, WTSSessionId, WTSUserName,
       WTSWinStationName, WTSDomainName, WTSConnectState, WTSClientBuildNumber, WTSClientName,
       WTSClientDirectory, WTSClientProductId, WTSClientHardwareId, WTSClientAddress, WTSClientDisplay,
       WTSClientProtocolType };

static BOOL ret_buf(const void *data, DWORD size, LPWSTR *out, LPDWORD bytes)
{
    void *p = LocalAlloc(LMEM_FIXED, size);
    if (!p) return FALSE;
    memcpy(p, data, size);
    *out = p;
    if (bytes) *bytes = size;
    return TRUE;
}

static BOOL ret_str(const WCHAR *s, LPWSTR *out, LPDWORD bytes)
{
    return ret_buf(s, (DWORD)(wcslen(s) + 1) * sizeof(WCHAR), out, bytes);
}

EXPORT BOOL WTSQuerySessionInformationW(HANDLE server, DWORD session, int cls, LPWSTR *out, LPDWORD bytes)
{
    (void)server; (void)session;
    if (!out) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    WCHAR buf[260];
    DWORD v;
    switch (cls) {
    case WTSSessionId: v = 1; return ret_buf(&v, sizeof v, out, bytes);
    case WTSConnectState: v = 0 /* WTSActive */; return ret_buf(&v, sizeof v, out, bytes);
    case WTSClientProtocolType: { USHORT t = 0; return ret_buf(&t, sizeof t, out, bytes); }
    case WTSUserName:
        if (!GetEnvironmentVariableW(L"USERNAME", buf, 260)) buf[0] = 0;
        return ret_str(buf, out, bytes);
    case WTSWinStationName: return ret_str(L"Console", out, bytes);
    case WTSDomainName: {
        DWORD n = 260;
        if (!GetComputerNameW(buf, &n)) buf[0] = 0;
        return ret_str(buf, out, bytes);
    }
    }
    SetLastError(ERROR_NOT_SUPPORTED);
    return FALSE;
}

EXPORT void WTSFreeMemory(LPVOID p) { LocalFree(p); }

EXPORT BOOL WTSRegisterSessionNotification(HWND hwnd, DWORD flags) { (void)hwnd; (void)flags; return TRUE; }
EXPORT BOOL WTSUnRegisterSessionNotification(HWND hwnd) { (void)hwnd; return TRUE; }
