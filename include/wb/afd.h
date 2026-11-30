/* afd.h - the socket device shared by wbcore (src/wbcore/sock.c) and
 * ws2_32.dll. A socket is a file opened on \Device\Afd; every operation is
 * an NtDeviceIoControlFile with one of the private codes below. The codes
 * and structures are WinBridge's own (Windows' AFD interface is not
 * documented); ws2_32, mswsock and nothing else use them.
 *
 * Addresses cross this interface in the Windows layout (AF_INET6 = 23).
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef WB_AFD_H
#define WB_AFD_H

#include "wb/nttypes.h"

#define WB_AFD_DEVICE_NAME  u"\\Device\\Afd"

/* CTL_CODE(FILE_DEVICE_NETWORK = 0x12, function, METHOD_NEITHER, FILE_ANY_ACCESS) */
#define WB_AFD_CODE(f) (0x00120000u | ((ULONG)(f) << 2) | 3u)
enum {
    WB_AFD_CREATE = WB_AFD_CODE(0x800),     /* in wb_afd_create */
    WB_AFD_BIND,                            /* in sockaddr, out sockaddr (bound name) */
    WB_AFD_LISTEN,                          /* in ULONG backlog */
    WB_AFD_CONNECT,                         /* in wb_afd_connect; may pend */
    WB_AFD_ACCEPT,                          /* in wb_afd_accept; may pend */
    WB_AFD_RECV,                            /* in wb_afd_xfer; may pend; Information = bytes */
    WB_AFD_SEND,                            /* in wb_afd_xfer; may pend */
    WB_AFD_SHUTDOWN,                        /* in ULONG how (SD_RECEIVE 0, SD_SEND 1, SD_BOTH 2) */
    WB_AFD_GETSOCKOPT,                      /* in wb_afd_sockopt, out value; Information = length */
    WB_AFD_SETSOCKOPT,                      /* in wb_afd_sockopt followed by the value */
    WB_AFD_GETNAME,                         /* in ULONG peer, out sockaddr; Information = length */
    WB_AFD_NBIO,                            /* in ULONG non-blocking */
    WB_AFD_NREAD,                           /* out ULONG bytes readable now */
    WB_AFD_ATMARK,                          /* out ULONG: no urgent data pending */
    WB_AFD_EVENT_SELECT,                    /* in wb_afd_event_select */
    WB_AFD_ASYNC_SELECT,                    /* in wb_afd_async_select */
    WB_AFD_ENUM_EVENTS,                     /* in HANDLE event to reset (or 0), out wb_afd_events */
    WB_AFD_INFO,                            /* out wb_afd_info */
};

/* ws2_32 issues ops with this ApcContext convention: the OVERLAPPED (or NULL
 * for a call that waits itself). WB_AFD_ASYNC in the flags of an op means
 * "overlapped": it pends even on a non-blocking socket. */
#define WB_AFD_ASYNC 0x80000000u

/* Winsock errors that have no NTSTATUS twin travel as customer statuses;
 * ntdll's RtlNtStatusToDosError hands the low word back unchanged. */
#define WB_STATUS_WSA(e) ((NTSTATUS)(0xE0570000u | (uint16_t)(e)))
#define WB_IS_STATUS_WSA(s) (((uint32_t)(s) & 0xFFFF0000u) == 0xE0570000u)

/* the largest socket address: SOCKADDR_IN6 (28 bytes), SOCKADDR_STORAGE is 128 */
#define WB_AFD_ADDR_MAX 128

typedef struct { ULONG len; char *buf; } WB_WSABUF;   /* WSABUF: ULONG then pointer */

typedef struct {
    int   family, type, protocol;
    ULONG flags;                            /* WSA_FLAG_OVERLAPPED etc., informative */
} wb_afd_create;

typedef struct {
    ULONG addr_len;
    uint8_t  addr[WB_AFD_ADDR_MAX];
    const void *send_buf;                   /* ConnectEx: data sent once connected */
    ULONG send_len;
    ULONG flags;                            /* WB_AFD_ASYNC */
} wb_afd_connect;

typedef struct {
    HANDLE target;                          /* socket that receives the connection */
    void  *buf;                             /* AcceptEx output buffer, or NULL */
    ULONG  recv_len, local_len, remote_len; /* AcceptEx layout of buf */
    ULONG  flags;                           /* WB_AFD_ASYNC */
} wb_afd_accept;

typedef struct {
    const WB_WSABUF *bufs;
    ULONG  count;
    ULONG  flags;                           /* MSG_PEEK/MSG_OOB/MSG_WAITALL | WB_AFD_ASYNC */
    void  *addr;                            /* RecvFrom: source out; SendTo: destination in */
    int   *addr_len;                        /* RecvFrom: in/out; SendTo: in */
    ULONG *out_flags;                       /* RecvFrom: MSG_TRUNC etc. out, may be NULL */
    void  *control;                         /* WSARecvMsg/WSASendMsg control data (WSABUF), or NULL */
    ULONG *control_len;
} wb_afd_xfer;

typedef struct { int level, name; ULONG len; } wb_afd_sockopt;   /* value follows (SETSOCKOPT) */

typedef struct { HANDLE event; ULONG mask; } wb_afd_event_select;

typedef struct { HANDLE hwnd; ULONG msg; ULONG mask; ULONG_PTR socket; } wb_afd_async_select;

#define WB_FD_MAX_EVENTS 10
typedef struct { ULONG events; int errors[WB_FD_MAX_EVENTS]; } wb_afd_events;   /* WSANETWORKEVENTS */

typedef struct {
    int   family, type, protocol;
    ULONG state;                            /* WB_AFD_STATE_* */
    ULONG rcvtimeo, sndtimeo;               /* SO_RCVTIMEO/SO_SNDTIMEO, ms (0 = none) */
    ULONG connect_time;                     /* seconds since connected, ~0u if not */
} wb_afd_info;
#define WB_AFD_STATE_BOUND      1
#define WB_AFD_STATE_LISTENING  2
#define WB_AFD_STATE_CONNECTING 4
#define WB_AFD_STATE_CONNECTED  8
#define WB_AFD_STATE_NONBLOCK   16
#define WB_AFD_STATE_SHUT_RD    32
#define WB_AFD_STATE_SHUT_WR    64

/* NtWbSockPoll: the WSAPOLLFD layout; handle == socket */
typedef struct { ULONG_PTR handle; int16_t events, revents; } wb_sock_pollfd;
#define WB_POLLERR    0x0001
#define WB_POLLHUP    0x0002
#define WB_POLLNVAL   0x0004
#define WB_POLLWRNORM 0x0010
#define WB_POLLWRBAND 0x0020
#define WB_POLLRDNORM 0x0100
#define WB_POLLRDBAND 0x0200
#define WB_POLLPRI    0x0400
#define WB_POLLCONNFAIL ((int16_t)0x8000)   /* private: a non-blocking connect failed (select exceptfds) */

/* NtWbNetInfo operations */
enum {
    WB_NET_GETADDRINFO = 1,  /* in wb_net_gai_in + node\0 service\0 (UTF-8), out wb_net_gai_out */
    WB_NET_GETNAMEINFO,      /* in wb_net_gni_in, out wb_net_gni_out */
    WB_NET_INTERFACES,       /* out ULONG count, ULONG pad, wb_net_if[count] (at offset 8) */
    WB_NET_DNS_SERVERS,      /* out wb_net_dns */
    WB_NET_BEST_ROUTE,       /* in sockaddr (destination), out wb_net_route */
};

/* Windows AI_* flags in, results in Windows layout */
typedef struct { int flags, family, socktype, protocol; ULONG node_len, service_len; } wb_net_gai_in;
typedef struct { int family, socktype, protocol; ULONG addr_len; uint8_t addr[28]; } wb_net_gai_entry;
typedef struct {
    ULONG count;
    ULONG canon_off;                        /* offset of the canonical name (UTF-8) from the start, 0 = none */
    wb_net_gai_entry e[];
} wb_net_gai_out;

typedef struct { int flags; ULONG addr_len; uint8_t addr[28]; } wb_net_gni_in;   /* Windows NI_* flags */
typedef struct { char host[1025]; char serv[32]; } wb_net_gni_out;

#define WB_NET_IF_ADDRS 8
typedef struct {
    char  name[32];                         /* Linux name: eth0, lo, wlan0 */
    ULONG index;
    ULONG flags;                            /* WB_NET_IF_* */
    ULONG mtu;
    ULONG type;                             /* IANA ifType: 6 ethernet, 24 loopback, 71 wifi, 131 tunnel */
    ULONG mac_len;
    uint8_t  mac[8];
    uint64_t speed;                         /* bits per second, 0 = unknown */
    ULONG naddr;
    struct { uint8_t addr[28]; ULONG prefix; } addr[WB_NET_IF_ADDRS];
} wb_net_if;
#define WB_NET_IF_UP        1
#define WB_NET_IF_RUNNING   2
#define WB_NET_IF_LOOPBACK  4
#define WB_NET_IF_MULTICAST 8
#define WB_NET_IF_DEFAULT  16               /* carries the IPv4 default route */

typedef struct {
    ULONG count;
    uint8_t  addr[4][28];
    char  domain[256];
} wb_net_dns;

typedef struct { uint8_t source[28]; ULONG source_len; ULONG if_index; } wb_net_route;

#endif
