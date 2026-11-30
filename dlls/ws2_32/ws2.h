/* ws2.h - shared declarations of ws2_32.dll's sources. A SOCKET is the
 * handle of a file opened on \Device\Afd; every call is a private ioctl
 * (wb/afd.h) that wbcore's sock.c serves from Linux sockets.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef WS2_H
#define WS2_H

#include "wb/minidll.h"
#include "wb/afd.h"

typedef UINT_PTR SOCKET;
#define INVALID_SOCKET ((SOCKET)~(UINT_PTR)0)
#define SOCKET_ERROR   (-1)

#define AF_UNSPEC 0
#define AF_INET   2
#define AF_INET6  23
#define SOCK_STREAM 1
#define SOCK_DGRAM  2
#define SOCK_RAW    3
#define IPPROTO_ICMP 1
#define IPPROTO_TCP  6
#define IPPROTO_UDP  17
#define IPPROTO_IPV6 41
#define IPPROTO_ICMPV6 58

#define WSA_IO_PENDING       997
#define WSA_IO_INCOMPLETE    996
#define WSA_INVALID_HANDLE   6
#define WSA_INVALID_PARAMETER 87
#define WSA_NOT_ENOUGH_MEMORY 8
#define WSA_OPERATION_ABORTED 995
#define WSAEINTR          10004
#define WSAEBADF          10009
#define WSAEACCES         10013
#define WSAEFAULT         10014
#define WSAEINVAL         10022
#define WSAEMFILE         10024
#define WSAEWOULDBLOCK    10035
#define WSAEINPROGRESS    10036
#define WSAEALREADY       10037
#define WSAENOTSOCK       10038
#define WSAEDESTADDRREQ   10039
#define WSAEMSGSIZE       10040
#define WSAEPROTOTYPE     10041
#define WSAENOPROTOOPT    10042
#define WSAEPROTONOSUPPORT 10043
#define WSAESOCKTNOSUPPORT 10044
#define WSAEOPNOTSUPP     10045
#define WSAEPFNOSUPPORT   10046
#define WSAEAFNOSUPPORT   10047
#define WSAEADDRINUSE     10048
#define WSAEADDRNOTAVAIL  10049
#define WSAENETDOWN       10050
#define WSAENETUNREACH    10051
#define WSAENETRESET      10052
#define WSAECONNABORTED   10053
#define WSAECONNRESET     10054
#define WSAENOBUFS        10055
#define WSAEISCONN        10056
#define WSAENOTCONN       10057
#define WSAESHUTDOWN      10058
#define WSAETIMEDOUT      10060
#define WSAECONNREFUSED   10061
#define WSAEHOSTUNREACH   10065
#define WSAVERNOTSUPPORTED 10092
#define WSANOTINITIALISED 10093
#define WSA_E_CANCELLED   10111
#define WSAHOST_NOT_FOUND 11001
#define WSATRY_AGAIN      11002
#define WSANO_RECOVERY    11003
#define WSANO_DATA        11004

typedef struct { ULONG len; char *buf; } WSABUF, *LPWSABUF;

typedef struct {
    ULONG_PTR Internal, InternalHigh;
    DWORD     Offset, OffsetHigh;
    HANDLE    hEvent;
} WSAOVERLAPPED;
typedef void (*LPWSAOVERLAPPED_COMPLETION_ROUTINE)(DWORD err, DWORD bytes, WSAOVERLAPPED *ov, DWORD flags);

struct sockaddr { USHORT sa_family; char sa_data[14]; };
struct in_addr { union { struct { BYTE b1, b2, b3, b4; } b; ULONG addr; } u; };
struct sockaddr_in { short sin_family; USHORT sin_port; ULONG sin_addr; char sin_zero[8]; };
struct sockaddr_in6 { short sin6_family; USHORT sin6_port; ULONG sin6_flowinfo; BYTE sin6_addr[16]; ULONG sin6_scope_id; };

typedef struct { struct sockaddr *lpSockaddr; int iSockaddrLength; } SOCKET_ADDRESS;

typedef struct {
    DWORD dwServiceFlags1, dwServiceFlags2, dwServiceFlags3, dwServiceFlags4;
    DWORD dwProviderFlags;
    GUID  ProviderId;
    DWORD dwCatalogEntryId;
    struct { int ChainLen; DWORD ChainEntries[7]; } ProtocolChain;
    int   iVersion, iAddressFamily, iMaxSockAddr, iMinSockAddr, iSocketType, iProtocol, iProtocolMaxOffset,
          iNetworkByteOrder, iSecurityScheme;
    DWORD dwMessageSize, dwProviderReserved;
    WCHAR szProtocol[256];
} WSAPROTOCOL_INFOW;

typedef struct {
    DWORD dwServiceFlags1, dwServiceFlags2, dwServiceFlags3, dwServiceFlags4;
    DWORD dwProviderFlags;
    GUID  ProviderId;
    DWORD dwCatalogEntryId;
    struct { int ChainLen; DWORD ChainEntries[7]; } ProtocolChain;
    int   iVersion, iAddressFamily, iMaxSockAddr, iMinSockAddr, iSocketType, iProtocol, iProtocolMaxOffset,
          iNetworkByteOrder, iSecurityScheme;
    DWORD dwMessageSize, dwProviderReserved;
    char  szProtocol[256];
} WSAPROTOCOL_INFOA;

/* kernel32 */
IMPORT HANDLE CreateEventW(void *, BOOL, BOOL, LPCWSTR);
IMPORT BOOL   SetEvent(HANDLE);
IMPORT BOOL   ResetEvent(HANDLE);
IMPORT BOOL   CloseHandle(HANDLE);
IMPORT DWORD  WaitForMultipleObjectsEx(DWORD, const HANDLE *, BOOL, DWORD, BOOL);
IMPORT HANDLE CreateThread(void *, SIZE_T, DWORD (__stdcall *)(void *), void *, DWORD, DWORD *);
IMPORT BOOL   GetComputerNameA(LPSTR, LPDWORD);
IMPORT BOOL   ReadFile(HANDLE, void *, DWORD, DWORD *, void *);

/* ws2_32.c */
extern LONG ws_started;
int  ws_error(NTSTATUS st);                       /* NTSTATUS -> WSA error */
int  ws_fail(NTSTATUS st);                        /* SetLastError(ws_error(st)), returns SOCKET_ERROR */
int  ws_set(int err);                             /* SetLastError(err), returns SOCKET_ERROR */
NTSTATUS ws_ioctl(SOCKET s, ULONG code, void *in, ULONG in_len, void *out, ULONG out_len, ULONG_PTR *info);
int  ws_info(SOCKET s, wb_afd_info *info);        /* 0 or a WSA error */
void ws_fill_protocol(WSAPROTOCOL_INFOW *p, int family, int type, int protocol);

/* names.c */
int  ws_addr_len(const struct sockaddr *sa);      /* 16, 28, or 0 for an unknown family */
int  ws_ntop(int family, const void *addr, char *out, int cap);    /* length, -1 = too small */
int  ws_pton(int family, const char *s, void *out);                 /* 1 ok, 0 bad */
size_t ws_strlcpy(char *d, const char *s, size_t cap);

#endif
