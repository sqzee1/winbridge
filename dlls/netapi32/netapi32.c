/* netapi32.c - LAN manager: no shares, no domain.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "wb/minidll.h"

#define ERROR_BAD_NETPATH 53

EXPORT DWORD NetShareEnum(LPWSTR server, DWORD level, BYTE **buf, DWORD max, LPDWORD read, LPDWORD total, LPDWORD resume)
{
    (void)server; (void)level; (void)max; (void)resume;
    if (buf) *buf = NULL;
    if (read) *read = 0;
    if (total) *total = 0;
    return ERROR_BAD_NETPATH;
}

EXPORT DWORD NetApiBufferFree(LPVOID buf) { LocalFree(buf); return 0; }
