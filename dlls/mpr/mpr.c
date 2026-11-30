/* mpr.c - network providers: there are none, nothing is a network drive.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "wb/minidll.h"

#define ERROR_NOT_CONNECTED 2250

EXPORT DWORD WNetGetUniversalNameW(LPCWSTR local, DWORD level, LPVOID buf, LPDWORD size)
{
    (void)local; (void)level; (void)buf; (void)size;
    return ERROR_NOT_CONNECTED;
}

EXPORT DWORD WNetGetConnectionW(LPCWSTR local, LPWSTR remote, LPDWORD size)
{
    (void)local; (void)remote; (void)size;
    return ERROR_NOT_CONNECTED;
}
