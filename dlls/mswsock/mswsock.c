/* mswsock.c - the Microsoft Winsock extensions. AcceptEx and friends live
 * in ws2_32 (they share its socket code); mswsock.def forwards to them.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "wb/minidll.h"

IMPORT int WSARecv(UINT_PTR s, void *bufs, DWORD count, DWORD *got, DWORD *flags, void *ov, void *cr);

/* WSARecvEx: recv that reports a partial message through *flags (MSG_PARTIAL) */
EXPORT int WSARecvEx(UINT_PTR s, char *buf, int len, int *flags)
{
    struct { ULONG len; char *buf; } b = { (ULONG)len, buf };
    DWORD got = 0, f = flags ? (DWORD)*flags : 0;
    if (WSARecv(s, &b, 1, &got, &f, NULL, NULL)) return -1;
    if (flags) *flags = (int)(f & 0x8000 /* MSG_PARTIAL */);
    return (int)got;
}
