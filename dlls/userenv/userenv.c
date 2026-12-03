/* userenv.c - user profiles: the profile directory is %USERPROFILE%.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "wb/minidll.h"

#define ERROR_FILE_NOT_FOUND      2
#define ERROR_INVALID_PARAMETER   87
#define ERROR_INSUFFICIENT_BUFFER 122

EXPORT BOOL GetUserProfileDirectoryW(HANDLE token, LPWSTR buf, LPDWORD size)
{
    (void)token;
    WCHAR tmp[260];
    DWORD n = GetEnvironmentVariableW(L"USERPROFILE", tmp, 260);
    if (!n || n >= 260) { SetLastError(ERROR_FILE_NOT_FOUND); return FALSE; }
    if (!size) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    if (!buf || *size <= n) { *size = n + 1; SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
    memcpy(buf, tmp, (n + 1) * sizeof(WCHAR));
    *size = n + 1;
    return TRUE;
}

/* group policy never changes */
EXPORT BOOL RegisterGPNotification(HANDLE event, BOOL machine) { (void)event; (void)machine; return TRUE; }
EXPORT BOOL UnregisterGPNotification(HANDLE event) { (void)event; return TRUE; }
