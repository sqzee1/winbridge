/* wininet.c - the WinINet calls programs use to ask "am I online?".
 * HTTP itself is not here yet: programs that need it bring their own stack.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "wb/minidll.h"
#include "wb/afd.h"

#define INTERNET_CONNECTION_LAN        0x02
#define INTERNET_CONNECTION_OFFLINE    0x20
#define INTERNET_CONNECTION_CONFIGURED 0x40
#define INTERNET_RAS_INSTALLED         0x10

/* online = some interface is up, running and carries the default route */
static int online(void)
{
    ULONG need = 0;
    NtWbNetInfo(WB_NET_INTERFACES, NULL, 0, NULL, 0, &need);
    if (!need) return 0;
    BYTE *buf = heap_alloc(need);
    if (!buf) return 0;
    int up = 0;
    if (NT_SUCCESS(NtWbNetInfo(WB_NET_INTERFACES, NULL, 0, buf, need, &need))) {
        ULONG n = *(ULONG *)buf;
        const wb_net_if *ifs = (const wb_net_if *)(buf + 8);
        for (ULONG i = 0; i < n; i++)
            if ((ifs[i].flags & (WB_NET_IF_UP | WB_NET_IF_RUNNING | WB_NET_IF_DEFAULT)) ==
                (WB_NET_IF_UP | WB_NET_IF_RUNNING | WB_NET_IF_DEFAULT)) up = 1;
    }
    heap_free(buf);
    return up;
}

EXPORT BOOL InternetGetConnectedState(DWORD *flags, DWORD reserved)
{
    (void)reserved;
    int up = online();
    if (flags) *flags = up ? (INTERNET_CONNECTION_LAN | INTERNET_CONNECTION_CONFIGURED) : INTERNET_CONNECTION_OFFLINE;
    return up ? TRUE : FALSE;
}

EXPORT BOOL InternetGetConnectedStateExW(DWORD *flags, WCHAR *name, DWORD name_len, DWORD reserved)
{
    if (name && name_len) {
        static const char lan[] = "LAN Connection";
        DWORD i = 0;
        for (; i + 1 < name_len && lan[i]; i++) name[i] = (WCHAR)lan[i];
        name[i] = 0;
    }
    return InternetGetConnectedState(flags, reserved);
}

EXPORT BOOL InternetGetConnectedStateExA(DWORD *flags, char *name, DWORD name_len, DWORD reserved)
{
    if (name && name_len) {
        static const char lan[] = "LAN Connection";
        DWORD i = 0;
        for (; i + 1 < name_len && lan[i]; i++) name[i] = lan[i];
        name[i] = 0;
    }
    return InternetGetConnectedState(flags, reserved);
}

EXPORT BOOL InternetCheckConnectionW(const WCHAR *url, DWORD flags, DWORD reserved)
{
    (void)url; (void)flags; (void)reserved;
    if (online()) return TRUE;
    SetLastError(12029);                               /* ERROR_INTERNET_CANNOT_CONNECT */
    return FALSE;
}
