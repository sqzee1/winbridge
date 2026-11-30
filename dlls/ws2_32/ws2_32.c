/* ws2_32.c - Winsock, the parts that need no sockets yet: start-up, the
 * host name and the error slot. Real sockets come with the network phase.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "wb/minidll.h"

IMPORT BOOL GetComputerNameA(LPSTR, LPDWORD);

#define WSAEFAULT         10014
#define WSAEINVAL         10022
#define WSAENOTSOCK       10038
#define WSAVERNOTSUPPORTED 10092
#define WSANOTINITIALISED 10093

typedef struct {
    WORD wVersion, wHighVersion;
    unsigned short iMaxSockets, iMaxUdpDg;
    char *lpVendorInfo;
    char szDescription[257];
    char szSystemStatus[129];
} WSADATA;

static LONG started;

static void copy_str(char *d, const char *s) { while ((*d++ = *s++)) ; }

EXPORT int WSAStartup(WORD version, WSADATA *data)
{
    if (!data) return WSAEFAULT;
    if ((version & 0xFF) < 1) return WSAVERNOTSUPPORTED;
    memset(data, 0, sizeof *data);
    data->wVersion = (version & 0xFF) >= 2 ? 0x0202 : version;
    data->wHighVersion = 0x0202;
    copy_str(data->szDescription, "WinSock 2.0");
    copy_str(data->szSystemStatus, "Running");
    __atomic_add_fetch(&started, 1, __ATOMIC_RELAXED);
    return 0;
}

EXPORT int WSACleanup(void)
{
    if (__atomic_load_n(&started, __ATOMIC_RELAXED) <= 0) { SetLastError(WSANOTINITIALISED); return -1; }
    __atomic_sub_fetch(&started, 1, __ATOMIC_RELAXED);
    return 0;
}

EXPORT int  WSAGetLastError(void) { return (int)GetLastError(); }
EXPORT void WSASetLastError(int e) { SetLastError((DWORD)e); }

EXPORT int gethostname(char *name, int len)
{
    char buf[64];
    DWORD n = sizeof buf;
    if (!name || len <= 0) { SetLastError(WSAEFAULT); return -1; }
    if (!GetComputerNameA(buf, &n)) { copy_str(buf, "localhost"); n = 9; }
    if ((int)n >= len) { SetLastError(WSAEFAULT); return -1; }
    memcpy(name, buf, n + 1);
    return 0;
}

EXPORT int WSAAsyncSelect(UINT_PTR s, HWND hwnd, UINT msg, LONG events)
{
    (void)s; (void)hwnd; (void)msg; (void)events;
    SetLastError(WSAENOTSOCK);
    return -1;
}
