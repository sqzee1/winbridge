/* ws2_32.c - Winsock sockets over wbcore's \Device\Afd (src/wbcore/sock.c).
 * A blocking call passes no event and no ApcContext: the host waits for it.
 * An overlapped call passes the OVERLAPPED as IO_STATUS_BLOCK and
 * ApcContext, its hEvent as event and WB_AFD_ASYNC in the flags; the host
 * completes it later (event, completion port) like Windows' AFD does.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "ws2.h"

LONG ws_started;

/* ---- errors ---- */

int ws_error(NTSTATUS st)
{
    if (WB_IS_STATUS_WSA(st)) return (int)((ULONG)st & 0xFFFF);
    switch ((ULONG)st) {
    case 0x00000000: return 0;
    case 0x00000103: return WSA_IO_PENDING;               /* STATUS_PENDING */
    case 0x80000005: return WSAEMSGSIZE;                  /* STATUS_BUFFER_OVERFLOW */
    case 0xC00000A3: return WSAEWOULDBLOCK;               /* STATUS_DEVICE_NOT_READY */
    case 0xC0000120: return WSA_OPERATION_ABORTED;        /* STATUS_CANCELLED */
    case 0xC0000236: return WSAECONNREFUSED;              /* STATUS_CONNECTION_REFUSED */
    case 0xC000020D: case 0xC000020C: case 0xC000013C:    /* RESET, DISCONNECTED, REMOTE_DISCONNECT */
        return WSAECONNRESET;
    case 0xC0000241: case 0xC000013B: return WSAECONNABORTED;   /* CONNECTION_ABORTED, LOCAL_DISCONNECT */
    case 0xC000023C: return WSAENETUNREACH;
    case 0xC000023D: return WSAEHOSTUNREACH;
    case 0xC000023F: return WSAECONNRESET;                /* STATUS_PORT_UNREACHABLE (UDP) */
    case 0xC00000B5: return WSAETIMEDOUT;                 /* STATUS_IO_TIMEOUT */
    case 0xC000023A: return WSAENOTCONN;                  /* STATUS_INVALID_CONNECTION */
    case 0xC000023B: return WSAEISCONN;                   /* STATUS_CONNECTION_ACTIVE */
    case 0xC000020A: return WSAEADDRINUSE;                /* STATUS_ADDRESS_ALREADY_EXISTS */
    case 0xC0000207: return WSAEADDRNOTAVAIL;             /* STATUS_INVALID_ADDRESS_COMPONENT */
    case 0xC000000D: return WSAEINVAL;                    /* STATUS_INVALID_PARAMETER */
    case 0xC0000005: return WSAEFAULT;                    /* STATUS_ACCESS_VIOLATION */
    case 0xC0000022: return WSAEACCES;                    /* STATUS_ACCESS_DENIED */
    case 0xC0000008: case 0xC0000024: return WSAENOTSOCK; /* INVALID_HANDLE, OBJECT_TYPE_MISMATCH */
    case 0xC0000017: case 0xC000009A: return WSAENOBUFS;  /* NO_MEMORY, INSUFFICIENT_RESOURCES */
    case 0xC00000BB: case 0xC0000002: return WSAEOPNOTSUPP;     /* NOT_SUPPORTED, NOT_IMPLEMENTED */
    case 0xC0000010: return WSAEOPNOTSUPP;                /* STATUS_INVALID_DEVICE_REQUEST */
    case 0xC0000184: return WSAEINVAL;                    /* STATUS_INVALID_DEVICE_STATE */
    case 0xC0000225: return WSAEINVAL;                    /* STATUS_NOT_FOUND */
    default:         return WSAEINVAL;
    }
}

DWORD WINAPI GetEnvironmentVariableA(const char *, char *, DWORD);
HANDLE WINAPI GetStdHandle(DWORD);
BOOL WINAPI WriteFile(HANDLE, const void *, DWORD, DWORD *, void *);
int ws_set(int err)
{
    static int dbg = -1;
    if (dbg < 0) { char b[4]; dbg = GetEnvironmentVariableA("WB_WS_DEBUG", b, sizeof b) > 0; }
    if (dbg && err != WSA_IO_PENDING && err != WSAEWOULDBLOCK) {
        char m[64]; int n = 0;
        const char *p = "ws2_32 err ";
        while (*p) m[n++] = *p++;
        for (int sh = 12; sh >= 0; sh -= 4) m[n++] = "0123456789abcdef"[(err >> sh) & 15];
        m[n++] = ' ';
        ULONG_PTR ra = (ULONG_PTR)__builtin_return_address(0);
        for (int sh = 44; sh >= 0; sh -= 4) m[n++] = "0123456789abcdef"[(ra >> sh) & 15];
        m[n++] = '\n';
        DWORD w; WriteFile(GetStdHandle((DWORD)-12), m, (DWORD)n, &w, NULL);
    }
    SetLastError((DWORD)err); return SOCKET_ERROR;
}
int ws_fail(NTSTATUS st) { return ws_set(ws_error(st)); }

static int ready(void)
{
    if (__atomic_load_n(&ws_started, __ATOMIC_RELAXED) > 0) return 1;
    SetLastError(WSANOTINITIALISED);
    return 0;
}

/* ---- start-up ---- */

typedef struct {
    WORD wVersion, wHighVersion;
    unsigned short iMaxSockets, iMaxUdpDg;
    char *lpVendorInfo;
    char szDescription[257];
    char szSystemStatus[129];
} WSADATA;

EXPORT int WSAStartup(WORD version, WSADATA *data)
{
    if (!data) return WSAEFAULT;
    if ((version & 0xFF) < 1) return WSAVERNOTSUPPORTED;
    memset(data, 0, sizeof *data);
    data->wVersion = (version & 0xFF) >= 2 ? 0x0202 : version;
    data->wHighVersion = 0x0202;
    ws_strlcpy(data->szDescription, "WinSock 2.0", sizeof data->szDescription);
    ws_strlcpy(data->szSystemStatus, "Running", sizeof data->szSystemStatus);
    __atomic_add_fetch(&ws_started, 1, __ATOMIC_RELAXED);
    return 0;
}

EXPORT int WSACleanup(void)
{
    if (__atomic_load_n(&ws_started, __ATOMIC_RELAXED) <= 0) return ws_set(WSANOTINITIALISED);
    __atomic_sub_fetch(&ws_started, 1, __ATOMIC_RELAXED);
    return 0;
}

EXPORT int  WSAGetLastError(void) { return (int)GetLastError(); }
EXPORT void WSASetLastError(int e) { SetLastError((DWORD)e); }

/* ---- the device ---- */

NTSTATUS ws_ioctl(SOCKET s, ULONG code, void *in, ULONG in_len, void *out, ULONG out_len, ULONG_PTR *info)
{
    IO_STATUS_BLOCK iosb;
    iosb.u.Status = 0;
    iosb.Information = 0;
    NTSTATUS st = NtDeviceIoControlFile((HANDLE)s, NULL, NULL, NULL, &iosb, code, in, in_len, out, out_len);
    if (info) *info = iosb.Information;
    return st;
}

int ws_info(SOCKET s, wb_afd_info *info)
{
    NTSTATUS st = ws_ioctl(s, WB_AFD_INFO, NULL, 0, info, sizeof *info, NULL);
    return NT_SUCCESS(st) ? 0 : ws_error(st);
}

/* an overlapped operation: OVERLAPPED = IO_STATUS_BLOCK, low bit of hEvent = no port */
static NTSTATUS ov_ioctl(SOCKET s, ULONG code, void *in, ULONG in_len, void *out, ULONG out_len, WSAOVERLAPPED *ov)
{
    ov->Internal = (ULONG_PTR)STATUS_PENDING;
    ov->InternalHigh = 0;
    HANDLE ev = (HANDLE)((ULONG_PTR)ov->hEvent & ~(ULONG_PTR)1);
    PVOID ctx = ((ULONG_PTR)ov->hEvent & 1) ? NULL : ov;
    return NtDeviceIoControlFile((HANDLE)s, ev, NULL, ctx, (PIO_STATUS_BLOCK)ov, code, in, in_len, out, out_len);
}

static SOCKET sock_new(int af, int type, int protocol, DWORD flags)
{
    if (!ready()) return INVALID_SOCKET;
    static const WCHAR dev[] = WB_AFD_DEVICE_NAME;
    UNICODE_STRING name = { (USHORT)(sizeof dev - 2), (USHORT)sizeof dev, (WCHAR *)dev };
    OBJECT_ATTRIBUTES oa = { sizeof oa, NULL, &name, 0x40 /* OBJ_CASE_INSENSITIVE */, NULL, NULL };
    IO_STATUS_BLOCK iosb;
    HANDLE h;
    NTSTATUS st = NtCreateFile(&h, 0xC0100000 /* GENERIC_READ|GENERIC_WRITE|SYNCHRONIZE */, &oa, &iosb, NULL, 0,
                               3 /* FILE_SHARE_READ|WRITE */, 1 /* FILE_OPEN */, 0, NULL, 0);
    if (!NT_SUCCESS(st)) { ws_fail(st); return INVALID_SOCKET; }
    wb_afd_create c = { af, type, protocol, flags };
    st = ws_ioctl((SOCKET)h, WB_AFD_CREATE, &c, sizeof c, NULL, 0, NULL);
    if (!NT_SUCCESS(st)) { NtClose(h); ws_fail(st); return INVALID_SOCKET; }
    return (SOCKET)h;
}

#define FROM_PROTOCOL_INFO (-1)

EXPORT SOCKET WSASocketW(int af, int type, int protocol, WSAPROTOCOL_INFOW *info, DWORD group, DWORD flags)
{
    (void)group;
    if (info) {
        if (af == FROM_PROTOCOL_INFO || !af) af = info->iAddressFamily;
        if (type == FROM_PROTOCOL_INFO || !type) type = info->iSocketType;
        if (protocol == FROM_PROTOCOL_INFO || !protocol) protocol = info->iProtocol;
    }
    return sock_new(af, type, protocol, flags);
}

EXPORT SOCKET WSASocketA(int af, int type, int protocol, WSAPROTOCOL_INFOA *info, DWORD group, DWORD flags)
{
    (void)group;
    if (info) {
        if (af == FROM_PROTOCOL_INFO || !af) af = info->iAddressFamily;
        if (type == FROM_PROTOCOL_INFO || !type) type = info->iSocketType;
        if (protocol == FROM_PROTOCOL_INFO || !protocol) protocol = info->iProtocol;
    }
    return sock_new(af, type, protocol, flags);
}

EXPORT SOCKET socket(int af, int type, int protocol)
{
    return sock_new(af, type, protocol, 1 /* WSA_FLAG_OVERLAPPED, as on Windows */);
}

EXPORT int closesocket(SOCKET s)
{
    if (!ready()) return SOCKET_ERROR;
    wb_afd_info i;
    int e = ws_info(s, &i);
    if (e) return ws_set(WSAENOTSOCK);
    NTSTATUS st = NtClose((HANDLE)s);
    return NT_SUCCESS(st) ? 0 : ws_fail(st);
}

EXPORT int bind(SOCKET s, const struct sockaddr *addr, int len)
{
    if (!ready()) return SOCKET_ERROR;
    if (!addr || len < 2) return ws_set(WSAEFAULT);
    BYTE out[WB_AFD_ADDR_MAX];
    NTSTATUS st = ws_ioctl(s, WB_AFD_BIND, (void *)addr, (ULONG)len, out, sizeof out, NULL);
    return NT_SUCCESS(st) ? 0 : ws_fail(st);
}

EXPORT int listen(SOCKET s, int backlog)
{
    if (!ready()) return SOCKET_ERROR;
    ULONG b = backlog <= 0 ? 1 : (ULONG)backlog;
    if (backlog == 0x7fffffff) b = 4096;               /* SOMAXCONN */
    NTSTATUS st = ws_ioctl(s, WB_AFD_LISTEN, &b, sizeof b, NULL, 0, NULL);
    return NT_SUCCESS(st) ? 0 : ws_fail(st);
}

static int do_connect(SOCKET s, const struct sockaddr *addr, int len, const void *send_buf, ULONG send_len,
                      DWORD *sent, WSAOVERLAPPED *ov)
{
    if (!addr || len < 2 || len > WB_AFD_ADDR_MAX) return ws_set(WSAEFAULT);
    wb_afd_connect c;
    memset(&c, 0, sizeof c);
    c.addr_len = (ULONG)len;
    memcpy(c.addr, addr, (size_t)len);
    c.send_buf = send_buf;
    c.send_len = send_len;
    if (ov) {
        c.flags = WB_AFD_ASYNC;
        NTSTATUS st = ov_ioctl(s, WB_AFD_CONNECT, &c, sizeof c, NULL, 0, ov);
        if (st == STATUS_PENDING) return ws_set(WSA_IO_PENDING);
        if (!NT_SUCCESS(st)) return ws_fail(st);
        if (sent) *sent = (DWORD)ov->InternalHigh;
        return 0;
    }
    ULONG_PTR info = 0;
    NTSTATUS st = ws_ioctl(s, WB_AFD_CONNECT, &c, sizeof c, NULL, 0, &info);
    if (!NT_SUCCESS(st)) {
        int e = ws_error(st);
        if (e == WSAEALREADY || e == WSAEWOULDBLOCK) {
            /* a non-blocking connect reports "in progress" the first time, then WSAEALREADY */
            return ws_set(e);
        }
        return ws_set(e);
    }
    if (sent) *sent = (DWORD)info;
    return 0;
}

EXPORT int connect(SOCKET s, const struct sockaddr *addr, int len)
{
    if (!ready()) return SOCKET_ERROR;
    return do_connect(s, addr, len, NULL, 0, NULL, NULL);
}

EXPORT int WSAConnect(SOCKET s, const struct sockaddr *addr, int len, LPWSABUF caller, LPWSABUF callee,
                      void *sqos, void *gqos)
{
    (void)caller; (void)sqos; (void)gqos;
    if (callee) callee->len = 0;
    return connect(s, addr, len);
}

/* ConnectEx: the socket must be bound already */
static BOOL __stdcall ws_ConnectEx(SOCKET s, const struct sockaddr *addr, int len, void *buf, DWORD buf_len,
                                   DWORD *sent, WSAOVERLAPPED *ov)
{
    wb_afd_info i;
    int e = ws_info(s, &i);
    if (e) { ws_set(e); return FALSE; }
    if (!(i.state & WB_AFD_STATE_BOUND)) { ws_set(WSAEINVAL); return FALSE; }
    if (!ov) { ws_set(WSAEINVAL); return FALSE; }
    return do_connect(s, addr, len, buf, buf_len, sent, ov) == 0;
}

static int do_getname(SOCKET s, int peer, struct sockaddr *addr, int *len)
{
    if (!ready()) return SOCKET_ERROR;
    if (!addr || !len) return ws_set(WSAEFAULT);
    BYTE out[WB_AFD_ADDR_MAX];
    ULONG which = (ULONG)peer;
    ULONG_PTR info = 0;
    NTSTATUS st = ws_ioctl(s, WB_AFD_GETNAME, &which, sizeof which, out, sizeof out, &info);
    if (!NT_SUCCESS(st)) {
        int e = ws_error(st);
        if (peer && e == WSAEINVAL) e = WSAENOTCONN;
        return ws_set(e);
    }
    if (*len < (int)info) return ws_set(WSAEFAULT);
    memcpy(addr, out, info);
    *len = (int)info;
    return 0;
}

EXPORT int getsockname(SOCKET s, struct sockaddr *addr, int *len) { return do_getname(s, 0, addr, len); }
EXPORT int getpeername(SOCKET s, struct sockaddr *addr, int *len) { return do_getname(s, 1, addr, len); }

typedef int (__stdcall *LPCONDITIONPROC)(LPWSABUF caller_id, LPWSABUF caller_data, void *sqos, void *gqos,
                                         LPWSABUF callee_id, LPWSABUF callee_data, UINT *group, DWORD_PTR ctx);

EXPORT SOCKET WSAAccept(SOCKET s, struct sockaddr *addr, int *len, LPCONDITIONPROC cond, DWORD_PTR ctx)
{
    if (!ready()) return INVALID_SOCKET;
    if (addr && (!len || *len < 16)) { ws_set(WSAEFAULT); return INVALID_SOCKET; }
    wb_afd_info i;
    int e = ws_info(s, &i);
    if (e) { ws_set(e); return INVALID_SOCKET; }
    if (!(i.state & WB_AFD_STATE_LISTENING)) { ws_set(WSAEINVAL); return INVALID_SOCKET; }
    SOCKET n = sock_new(i.family, i.type, i.protocol, 1);
    if (n == INVALID_SOCKET) return INVALID_SOCKET;
    wb_afd_accept a = { (HANDLE)n, NULL, 0, 0, 0, 0 };
    NTSTATUS st = ws_ioctl(s, WB_AFD_ACCEPT, &a, sizeof a, NULL, 0, NULL);
    if (!NT_SUCCESS(st)) { NtClose((HANDLE)n); ws_fail(st); return INVALID_SOCKET; }
    BYTE peer[WB_AFD_ADDR_MAX];
    int plen = sizeof peer;
    if (do_getname(n, 1, (struct sockaddr *)peer, &plen)) plen = 0;
    if (cond) {
        WSABUF caller = { (ULONG)plen, (char *)peer };
        UINT group = 0;
        int r = cond(&caller, NULL, NULL, NULL, NULL, NULL, &group, ctx);
        if (r != 0 /* CF_ACCEPT */) {
            NtClose((HANDLE)n);
            ws_set(r == 2 /* CF_DEFER */ ? WSATRY_AGAIN : WSAECONNREFUSED);
            return INVALID_SOCKET;
        }
    }
    if (addr) {
        int l = plen < *len ? plen : *len;
        memcpy(addr, peer, (size_t)l);
        *len = plen;
    }
    return n;
}

EXPORT SOCKET accept(SOCKET s, struct sockaddr *addr, int *len) { return WSAAccept(s, addr, len, NULL, 0); }

/* AcceptEx: the buffer gets the first data (recv_len bytes), then for each
 * address a ULONG length and the address (GetAcceptExSockaddrs reads them) */
EXPORT BOOL __stdcall AcceptEx(SOCKET listener, SOCKET acceptor, void *buf, DWORD recv_len, DWORD local_len,
                               DWORD remote_len, DWORD *received, WSAOVERLAPPED *ov)
{
    if (received) *received = 0;
    if (!ov) { ws_set(WSAEINVAL); return FALSE; }
    if (!buf || local_len < 16 + 4 || remote_len < 16 + 4) { ws_set(WSAEFAULT); return FALSE; }
    wb_afd_accept a = { (HANDLE)acceptor, buf, recv_len, local_len, remote_len, WB_AFD_ASYNC };
    NTSTATUS st = ov_ioctl(listener, WB_AFD_ACCEPT, &a, sizeof a, NULL, 0, ov);
    if (st == STATUS_PENDING) { ws_set(WSA_IO_PENDING); return FALSE; }
    if (!NT_SUCCESS(st)) { ws_fail(st); return FALSE; }
    if (received) *received = (DWORD)ov->InternalHigh;
    return TRUE;
}

EXPORT void __stdcall GetAcceptExSockaddrs(void *buf, DWORD recv_len, DWORD local_len, DWORD remote_len,
                                           struct sockaddr **local, int *local_size,
                                           struct sockaddr **remote, int *remote_size)
{
    BYTE *p = (BYTE *)buf + recv_len;
    if (local)      *local = (struct sockaddr *)(p + 4);
    if (local_size) *local_size = (int)*(ULONG *)p;
    p += local_len;
    if (remote)      *remote = (struct sockaddr *)(p + 4);
    if (remote_size) *remote_size = (int)*(ULONG *)p;
    (void)remote_len;
}

EXPORT int shutdown(SOCKET s, int how)
{
    if (!ready()) return SOCKET_ERROR;
    ULONG h = (ULONG)how;
    NTSTATUS st = ws_ioctl(s, WB_AFD_SHUTDOWN, &h, sizeof h, NULL, 0, NULL);
    return NT_SUCCESS(st) ? 0 : ws_fail(st);
}

/* DisconnectEx: a shutdown whose completion reaches the event / port */
static BOOL __stdcall ws_DisconnectEx(SOCKET s, WSAOVERLAPPED *ov, DWORD flags, DWORD reserved)
{
    (void)flags; (void)reserved;
    ULONG h = 1;                                        /* SD_SEND */
    NTSTATUS st = ov ? ov_ioctl(s, WB_AFD_SHUTDOWN, &h, sizeof h, NULL, 0, ov)
                     : ws_ioctl(s, WB_AFD_SHUTDOWN, &h, sizeof h, NULL, 0, NULL);
    if (!NT_SUCCESS(st)) { ws_fail(st); return FALSE; }
    return TRUE;
}

/* ---- data ---- */

static int xfer(SOCKET s, ULONG code, LPWSABUF bufs, DWORD count, DWORD *done, DWORD *flags, ULONG in_flags,
                void *addr, int *addr_len, WSAOVERLAPPED *ov, LPWSAOVERLAPPED_COMPLETION_ROUTINE cr,
                void *control, ULONG *control_len)
{
    if (!ready()) return SOCKET_ERROR;
    if (cr) return ws_set(WSAEOPNOTSUPP);              /* completion routines need user APCs */
    if (count && !bufs) return ws_set(WSAEFAULT);
    wb_afd_xfer x;
    memset(&x, 0, sizeof x);
    x.bufs = (const WB_WSABUF *)bufs;
    x.count = count;
    x.flags = in_flags;
    x.addr = addr;
    x.addr_len = addr_len;
    x.control = control;
    x.control_len = control_len;
    if (ov) {
        x.flags |= WB_AFD_ASYNC;
        if (code == WB_AFD_RECV) { ov->Offset = 0; x.out_flags = (ULONG *)&ov->Offset; }
        NTSTATUS st = ov_ioctl(s, code, &x, sizeof x, NULL, 0, ov);
        if (st == STATUS_PENDING) return ws_set(WSA_IO_PENDING);
        if (done) *done = (DWORD)ov->InternalHigh;
        if (flags && code == WB_AFD_RECV) *flags = ov->Offset;
        if (!NT_SUCCESS(st)) return ws_fail(st);
        return 0;
    }
    ULONG out_flags = 0;
    if (code == WB_AFD_RECV) x.out_flags = &out_flags;
    ULONG_PTR info = 0;
    NTSTATUS st = ws_ioctl(s, code, &x, sizeof x, NULL, 0, &info);
    if (done) *done = (DWORD)info;
    if (flags && code == WB_AFD_RECV) *flags = out_flags;
    if (!NT_SUCCESS(st)) return ws_fail(st);
    return 0;
}

EXPORT int WSARecv(SOCKET s, LPWSABUF bufs, DWORD count, DWORD *got, DWORD *flags, WSAOVERLAPPED *ov,
                   LPWSAOVERLAPPED_COMPLETION_ROUTINE cr)
{
    if (!flags) return ws_set(WSAEFAULT);
    return xfer(s, WB_AFD_RECV, bufs, count, got, flags, *flags, NULL, NULL, ov, cr, NULL, NULL);
}

EXPORT int WSARecvFrom(SOCKET s, LPWSABUF bufs, DWORD count, DWORD *got, DWORD *flags, struct sockaddr *from,
                       int *from_len, WSAOVERLAPPED *ov, LPWSAOVERLAPPED_COMPLETION_ROUTINE cr)
{
    if (!flags) return ws_set(WSAEFAULT);
    if (from && !from_len) return ws_set(WSAEFAULT);
    return xfer(s, WB_AFD_RECV, bufs, count, got, flags, *flags, from, from_len, ov, cr, NULL, NULL);
}

EXPORT int WSASend(SOCKET s, LPWSABUF bufs, DWORD count, DWORD *sent, DWORD flags, WSAOVERLAPPED *ov,
                   LPWSAOVERLAPPED_COMPLETION_ROUTINE cr)
{
    return xfer(s, WB_AFD_SEND, bufs, count, sent, NULL, flags, NULL, NULL, ov, cr, NULL, NULL);
}

EXPORT int WSASendTo(SOCKET s, LPWSABUF bufs, DWORD count, DWORD *sent, DWORD flags, const struct sockaddr *to,
                     int to_len, WSAOVERLAPPED *ov, LPWSAOVERLAPPED_COMPLETION_ROUTINE cr)
{
    int len = to_len;
    return xfer(s, WB_AFD_SEND, bufs, count, sent, NULL, flags, (void *)to, to ? &len : NULL, ov, cr, NULL, NULL);
}

typedef struct {
    struct sockaddr *name;
    int     namelen;
    LPWSABUF lpBuffers;
    ULONG   dwBufferCount;
    WSABUF  Control;
    ULONG   dwFlags;
} WSAMSG;

EXPORT int WSASendMsg(SOCKET s, WSAMSG *msg, DWORD flags, DWORD *sent, WSAOVERLAPPED *ov,
                      LPWSAOVERLAPPED_COMPLETION_ROUTINE cr)
{
    if (!msg) return ws_set(WSAEFAULT);
    int len = msg->namelen;
    return xfer(s, WB_AFD_SEND, msg->lpBuffers, msg->dwBufferCount, sent, NULL, flags,
                msg->name, msg->name ? &len : NULL, ov, cr,
                msg->Control.len ? msg->Control.buf : NULL, msg->Control.len ? &msg->Control.len : NULL);
}

static int __stdcall ws_WSARecvMsg(SOCKET s, WSAMSG *msg, DWORD *got, WSAOVERLAPPED *ov,
                                   LPWSAOVERLAPPED_COMPLETION_ROUTINE cr)
{
    if (!msg) return ws_set(WSAEFAULT);
    ULONG in_flags = msg->dwFlags;
    msg->dwFlags = 0;
    int r = xfer(s, WB_AFD_RECV, msg->lpBuffers, msg->dwBufferCount, got, NULL, in_flags,
                 msg->name, msg->name ? &msg->namelen : NULL, ov, cr,
                 msg->Control.buf, &msg->Control.len);
    if (ov && r == 0) msg->dwFlags = ov->Offset;
    return r;
}

EXPORT int recv(SOCKET s, char *buf, int len, int flags)
{
    WSABUF b = { (ULONG)len, buf };
    DWORD got = 0, f = (DWORD)flags;
    if (len < 0) return ws_set(WSAEFAULT);
    if (xfer(s, WB_AFD_RECV, &b, 1, &got, &f, f, NULL, NULL, NULL, NULL, NULL, NULL)) return SOCKET_ERROR;
    return (int)got;
}

EXPORT int recvfrom(SOCKET s, char *buf, int len, int flags, struct sockaddr *from, int *from_len)
{
    WSABUF b = { (ULONG)len, buf };
    DWORD got = 0, f = (DWORD)flags;
    if (len < 0) return ws_set(WSAEFAULT);
    if (from && !from_len) return ws_set(WSAEFAULT);
    if (xfer(s, WB_AFD_RECV, &b, 1, &got, &f, f, from, from_len, NULL, NULL, NULL, NULL)) return SOCKET_ERROR;
    return (int)got;
}

EXPORT int send(SOCKET s, const char *buf, int len, int flags)
{
    WSABUF b = { (ULONG)len, (char *)buf };
    DWORD sent = 0;
    if (len < 0) return ws_set(WSAEFAULT);
    if (xfer(s, WB_AFD_SEND, &b, 1, &sent, NULL, (ULONG)flags, NULL, NULL, NULL, NULL, NULL, NULL)) return SOCKET_ERROR;
    return (int)sent;
}

EXPORT int sendto(SOCKET s, const char *buf, int len, int flags, const struct sockaddr *to, int to_len)
{
    WSABUF b = { (ULONG)len, (char *)buf };
    DWORD sent = 0;
    int l = to_len;
    if (len < 0) return ws_set(WSAEFAULT);
    if (xfer(s, WB_AFD_SEND, &b, 1, &sent, NULL, (ULONG)flags, (void *)to, to ? &l : NULL, NULL, NULL, NULL, NULL))
        return SOCKET_ERROR;
    return (int)sent;
}

/* TransmitFile: head, file, tail sent with blocking sends */
typedef struct { void *Head; DWORD HeadLength; void *Tail; DWORD TailLength; } TRANSMIT_FILE_BUFFERS;

static int send_all(SOCKET s, const char *p, DWORD n, DWORD *total)
{
    while (n) {
        int r = send(s, p, (int)n, 0);
        if (r == SOCKET_ERROR) {
            if (GetLastError() != WSAEWOULDBLOCK) return -1;
            wb_sock_pollfd pf = { s, WB_POLLWRNORM, 0 };
            ULONG nr;
            NtWbSockPoll(&pf, 1, NULL, &nr);
            continue;
        }
        p += r; n -= (DWORD)r; *total += (DWORD)r;
    }
    return 0;
}

EXPORT BOOL __stdcall TransmitFile(SOCKET s, HANDLE file, DWORD bytes, DWORD per_send, WSAOVERLAPPED *ov,
                                   TRANSMIT_FILE_BUFFERS *tb, DWORD flags)
{
    (void)per_send;
    DWORD total = 0;
    int bad = 0;
    if (tb && tb->Head && tb->HeadLength) bad = send_all(s, tb->Head, tb->HeadLength, &total);
    if (!bad && file) {
        char *buf = heap_alloc(65536);
        if (!buf) { ws_set(WSAENOBUFS); return FALSE; }
        DWORD left = bytes ? bytes : 0xFFFFFFFF;
        while (left && !bad) {
            DWORD got = 0, want = left < 65536 ? left : 65536;
            if (!ReadFile(file, buf, want, &got, NULL) || !got) break;
            bad = send_all(s, buf, got, &total);
            left -= got;
        }
        heap_free(buf);
    }
    if (!bad && tb && tb->Tail && tb->TailLength) bad = send_all(s, tb->Tail, tb->TailLength, &total);
    if (!bad && (flags & 1 /* TF_DISCONNECT */)) shutdown(s, 1);
    if (bad) return FALSE;
    if (ov) {
        ov->InternalHigh = total;
        ov->Internal = 0;
        HANDLE ev = (HANDLE)((ULONG_PTR)ov->hEvent & ~(ULONG_PTR)1);
        if (ev) SetEvent(ev);
    }
    return TRUE;
}

/* ---- results ---- */

EXPORT BOOL WSAGetOverlappedResult(SOCKET s, WSAOVERLAPPED *ov, DWORD *bytes, BOOL wait, DWORD *flags)
{
    (void)s;
    if (!ov || !bytes || !flags) { ws_set(WSAEFAULT); return FALSE; }
    if (__atomic_load_n(&ov->Internal, __ATOMIC_ACQUIRE) == (ULONG_PTR)STATUS_PENDING) {
        if (!wait) { ws_set(WSA_IO_INCOMPLETE); return FALSE; }
        HANDLE ev = (HANDLE)((ULONG_PTR)ov->hEvent & ~(ULONG_PTR)1);
        if (ev) NtWaitForSingleObject(ev, FALSE, NULL);
        while (__atomic_load_n(&ov->Internal, __ATOMIC_ACQUIRE) == (ULONG_PTR)STATUS_PENDING) {
            LARGE_INTEGER t;
            t.QuadPart = -10000;
            NtDelayExecution(FALSE, &t);
        }
    }
    *bytes = (DWORD)ov->InternalHigh;
    *flags = ov->Offset;
    NTSTATUS st = (NTSTATUS)ov->Internal;
    if (!NT_SUCCESS(st)) { ws_fail(st); return FALSE; }
    return TRUE;
}

/* ---- options ---- */

#define SOL_SOCKET 0xffff
#define SO_PROTOCOL_INFOA 0x2004
#define SO_PROTOCOL_INFOW 0x2005
#define SO_OPENTYPE       0x7008

void ws_fill_protocol(WSAPROTOCOL_INFOW *p, int family, int type, int protocol)
{
    static const GUID tcpip = { 0xe70f1aa0, 0xab8b, 0x11cf, { 0x8c, 0xa3, 0x00, 0x80, 0x5f, 0x48, 0xa1, 0x92 } };
    static const GUID tcpip6 = { 0xf9eab0c0, 0x26d4, 0x11d0, { 0xbb, 0xbf, 0x00, 0xaa, 0x00, 0x6c, 0x34, 0xe4 } };
    memset(p, 0, sizeof *p);
    if (!protocol) protocol = type == SOCK_STREAM ? IPPROTO_TCP : type == SOCK_DGRAM ? IPPROTO_UDP : 0;
    p->ProviderId = family == AF_INET6 ? tcpip6 : tcpip;
    p->dwCatalogEntryId = (family == AF_INET6 ? 1018 : 1001) + (type == SOCK_DGRAM ? 1 : type == SOCK_RAW ? 2 : 0);
    p->ProtocolChain.ChainLen = 1;                     /* BASE_PROTOCOL */
    p->iVersion = 2;
    p->iAddressFamily = family;
    p->iMaxSockAddr = family == AF_INET6 ? 28 : 16;
    p->iMinSockAddr = family == AF_INET6 ? 28 : 16;
    p->iSocketType = type;
    p->iProtocol = protocol;
    p->iNetworkByteOrder = 0;                          /* BIGENDIAN */
    p->dwProviderFlags = 8;                            /* PFL_MATCHES_PROTOCOL_ZERO */
    const char *name;
    if (type == SOCK_STREAM) {
        p->dwServiceFlags1 = 0x20066;                  /* GUARANTEED_DELIVERY|ORDER|GRACEFUL_CLOSE|EXPEDITED|IFS_HANDLES */
        p->dwMessageSize = 0;
        name = family == AF_INET6 ? "MSAFD Tcpip [TCP/IPv6]" : "MSAFD Tcpip [TCP/IP]";
    } else if (type == SOCK_DGRAM) {
        p->dwServiceFlags1 = 0x20609;                  /* CONNECTIONLESS|MESSAGE_ORIENTED|BROADCAST|MULTIPOINT|IFS */
        p->dwMessageSize = 65527;
        name = family == AF_INET6 ? "MSAFD Tcpip [UDP/IPv6]" : "MSAFD Tcpip [UDP/IP]";
    } else {
        p->dwServiceFlags1 = 0x20609;
        p->dwMessageSize = 32768;
        p->iProtocolMaxOffset = 255;
        name = family == AF_INET6 ? "MSAFD Tcpip [RAW/IPv6]" : "MSAFD Tcpip [RAW/IP]";
    }
    for (int i = 0; name[i]; i++) p->szProtocol[i] = (WCHAR)name[i];
}

static void protocol_w_to_a(const WSAPROTOCOL_INFOW *w, WSAPROTOCOL_INFOA *a)
{
    memcpy(a, w, (size_t)((const char *)w->szProtocol - (const char *)w));
    for (int i = 0; i < 256; i++) a->szProtocol[i] = (char)w->szProtocol[i];
}

EXPORT int getsockopt(SOCKET s, int level, int name, char *val, int *len)
{
    if (!ready()) return SOCKET_ERROR;
    if (!val || !len) return ws_set(WSAEFAULT);
    if (level == SOL_SOCKET && (name == SO_PROTOCOL_INFOW || name == SO_PROTOCOL_INFOA)) {
        wb_afd_info i;
        int e = ws_info(s, &i);
        if (e) return ws_set(e);
        WSAPROTOCOL_INFOW w;
        ws_fill_protocol(&w, i.family, i.type, i.protocol);
        if (name == SO_PROTOCOL_INFOW) {
            if (*len < (int)sizeof w) { *len = sizeof w; return ws_set(WSAEFAULT); }
            memcpy(val, &w, sizeof w);
            *len = sizeof w;
        } else {
            if (*len < (int)sizeof(WSAPROTOCOL_INFOA)) { *len = sizeof(WSAPROTOCOL_INFOA); return ws_set(WSAEFAULT); }
            protocol_w_to_a(&w, (WSAPROTOCOL_INFOA *)val);
            *len = sizeof(WSAPROTOCOL_INFOA);
        }
        return 0;
    }
    if (level == SOL_SOCKET && name == SO_OPENTYPE) {
        if (*len < 4) return ws_set(WSAEFAULT);
        *(int *)val = 0;
        *len = 4;
        return 0;
    }
    wb_afd_sockopt o = { level, name, (ULONG)*len };
    ULONG_PTR info = 0;
    NTSTATUS st = ws_ioctl(s, WB_AFD_GETSOCKOPT, &o, sizeof o, val, (ULONG)*len, &info);
    if (!NT_SUCCESS(st)) return ws_fail(st);
    *len = (int)info;
    return 0;
}

EXPORT int setsockopt(SOCKET s, int level, int name, const char *val, int len)
{
    if (!ready()) return SOCKET_ERROR;
    if (level == SOL_SOCKET && name == SO_OPENTYPE) return 0;
    if (len < 0 || (len && !val)) return ws_set(WSAEFAULT);
    BYTE stack[64];
    ULONG total = sizeof(wb_afd_sockopt) + (ULONG)len;
    BYTE *buf = total <= sizeof stack ? stack : heap_alloc(total);
    if (!buf) return ws_set(WSAENOBUFS);
    wb_afd_sockopt *o = (wb_afd_sockopt *)buf;
    o->level = level;
    o->name = name;
    o->len = (ULONG)len;
    if (len) memcpy(o + 1, val, (size_t)len);
    NTSTATUS st = ws_ioctl(s, WB_AFD_SETSOCKOPT, buf, total, NULL, 0, NULL);
    if (buf != stack) heap_free(buf);
    return NT_SUCCESS(st) ? 0 : ws_fail(st);
}

/* ---- ioctls ---- */

#define FIONBIO   0x8004667E
#define FIONREAD  0x4004667F
#define SIOCATMARK 0x40047307

EXPORT int ioctlsocket(SOCKET s, LONG cmd, ULONG *arg)
{
    if (!ready()) return SOCKET_ERROR;
    if (!arg) return ws_set(WSAEFAULT);
    NTSTATUS st;
    switch ((ULONG)cmd) {
    case FIONBIO: {
        ULONG v = *arg != 0;
        st = ws_ioctl(s, WB_AFD_NBIO, &v, sizeof v, NULL, 0, NULL);
        break;
    }
    case FIONREAD:   st = ws_ioctl(s, WB_AFD_NREAD, NULL, 0, arg, sizeof *arg, NULL); break;
    case SIOCATMARK: st = ws_ioctl(s, WB_AFD_ATMARK, NULL, 0, arg, sizeof *arg, NULL); break;
    default: return ws_set(WSAEINVAL);
    }
    return NT_SUCCESS(st) ? 0 : ws_fail(st);
}

static const GUID guid_acceptex   = { 0xb5367df1, 0xcbac, 0x11cf, { 0x95, 0xca, 0x00, 0x80, 0x5f, 0x48, 0xa1, 0x92 } };
static const GUID guid_getsockaddrs = { 0xb5367df2, 0xcbac, 0x11cf, { 0x95, 0xca, 0x00, 0x80, 0x5f, 0x48, 0xa1, 0x92 } };
static const GUID guid_transmitfile = { 0xb5367df0, 0xcbac, 0x11cf, { 0x95, 0xca, 0x00, 0x80, 0x5f, 0x48, 0xa1, 0x92 } };
static const GUID guid_connectex  = { 0x25a207b9, 0xddf3, 0x4660, { 0x8e, 0xe9, 0x76, 0xe5, 0x8c, 0x74, 0x06, 0x3e } };
static const GUID guid_disconnectex = { 0x7fda2e11, 0x8630, 0x436f, { 0xa0, 0x31, 0xf5, 0x36, 0xa6, 0xee, 0xc1, 0x57 } };
static const GUID guid_recvmsg    = { 0xf689d7c8, 0x6f1f, 0x436b, { 0x8a, 0x53, 0xe5, 0x4f, 0xe3, 0x51, 0xc3, 0x22 } };
static const GUID guid_sendmsg    = { 0xa441e712, 0x754f, 0x43ca, { 0x84, 0xa7, 0x0d, 0xee, 0x44, 0xcf, 0x60, 0x6d } };

#define SIO_GET_EXTENSION_FUNCTION_POINTER 0xC8000006
#define SIO_KEEPALIVE_VALS          0x98000004
#define SIO_UDP_CONNRESET           0x9800000C
#define SIO_UDP_NETRESET            0x9800000F
#define SIO_LOOPBACK_FAST_PATH      0x98000010
#define SIO_ADDRESS_LIST_QUERY      0x48000016
#define SIO_ADDRESS_LIST_CHANGE     0x28000017
#define SIO_ROUTING_INTERFACE_QUERY 0xC8000014
#define SIO_BSP_HANDLE              0x4800001B
#define SIO_BSP_HANDLE_SELECT       0x4800001C
#define SIO_BSP_HANDLE_POLL         0x4800001D
#define SIO_BASE_HANDLE             0x48000022
#define SIO_GET_INTERFACE_LIST      0x4004747F
#define SIO_IDEAL_SEND_BACKLOG_QUERY 0x4004747B
#define SIO_TCP_SET_ACK_FREQUENCY   0x98000017

/* the interfaces' addresses of one family (0 = all) */
static wb_net_if *get_ifs(ULONG *count)
{
    ULONG need = 0;
    NTSTATUS st = NtWbNetInfo(WB_NET_INTERFACES, NULL, 0, NULL, 0, &need);
    for (int tries = 0; tries < 4; tries++) {
        BYTE *buf = heap_alloc(need ? need : 4);
        if (!buf) return NULL;
        st = NtWbNetInfo(WB_NET_INTERFACES, NULL, 0, buf, need, &need);
        if (NT_SUCCESS(st)) { *count = *(ULONG *)buf; return (wb_net_if *)buf; }
        heap_free(buf);
        if (st != STATUS_BUFFER_TOO_SMALL) return NULL;
    }
    return NULL;
}
#define IFS_OF(buf) ((wb_net_if *)((BYTE *)(buf) + 8))

static int address_list(int family, void *out, DWORD out_len, DWORD *ret)
{
    ULONG n = 0;
    wb_net_if *buf = get_ifs(&n);
    if (!buf) return WSAENOBUFS;
    wb_net_if *ifs = IFS_OF(buf);
    ULONG count = 0, bytes = 0;
    for (ULONG i = 0; i < n; i++)
        for (ULONG j = 0; j < ifs[i].naddr; j++) {
            int f = *(USHORT *)ifs[i].addr[j].addr;
            if ((ifs[i].flags & WB_NET_IF_UP) && (!family || f == family)) { count++; bytes += f == AF_INET6 ? 28 : 16; }
        }
    DWORD need = 8 + count * (DWORD)sizeof(SOCKET_ADDRESS) + bytes;   /* iAddressCount (padded) + array */
    *ret = need;
    if (!out || out_len < need) { heap_free(buf); return WSAEFAULT; }
    BYTE *base = out;
    *(int *)base = (int)count;
    SOCKET_ADDRESS *sa = (SOCKET_ADDRESS *)(base + 8);
    BYTE *data = base + 8 + count * sizeof(SOCKET_ADDRESS);
    ULONG k = 0;
    for (ULONG i = 0; i < n; i++)
        for (ULONG j = 0; j < ifs[i].naddr; j++) {
            int f = *(USHORT *)ifs[i].addr[j].addr;
            if (!(ifs[i].flags & WB_NET_IF_UP) || (family && f != family)) continue;
            int l = f == AF_INET6 ? 28 : 16;
            memcpy(data, ifs[i].addr[j].addr, (size_t)l);
            sa[k].lpSockaddr = (struct sockaddr *)data;
            sa[k].iSockaddrLength = l;
            data += l;
            k++;
        }
    heap_free(buf);
    return 0;
}

/* INTERFACE_INFO: flags + three sockaddr_gen (24 bytes each), IPv4 only */
static int interface_list(void *out, DWORD out_len, DWORD *ret)
{
    ULONG n = 0;
    wb_net_if *buf = get_ifs(&n);
    if (!buf) return WSAENOBUFS;
    wb_net_if *ifs = IFS_OF(buf);
    DWORD used = 0;
    for (ULONG i = 0; i < n; i++)
        for (ULONG j = 0; j < ifs[i].naddr; j++) {
            const struct sockaddr_in *a = (const struct sockaddr_in *)ifs[i].addr[j].addr;
            if (a->sin_family != AF_INET) continue;
            if (used + 76 > out_len) { heap_free(buf); *ret = used; return WSAEFAULT; }
            BYTE *e = (BYTE *)out + used;
            memset(e, 0, 76);
            ULONG fl = 0;
            if (ifs[i].flags & WB_NET_IF_UP) fl |= 1;
            if (ifs[i].flags & WB_NET_IF_LOOPBACK) fl |= 4; else fl |= 2;   /* IFF_BROADCAST */
            if (ifs[i].flags & WB_NET_IF_MULTICAST) fl |= 0x10;
            *(ULONG *)e = fl;
            memcpy(e + 4, a, 16);
            ULONG prefix = ifs[i].addr[j].prefix;
            ULONG mask = prefix ? 0xFFFFFFFFu << (32 - prefix) : 0;
            ULONG nmask = ((mask >> 24) & 0xFF) | ((mask >> 8) & 0xFF00) | ((mask << 8) & 0xFF0000) | (mask << 24);
            struct sockaddr_in *bc = (struct sockaddr_in *)(e + 28), *mk = (struct sockaddr_in *)(e + 52);
            bc->sin_family = AF_INET;
            bc->sin_addr = (a->sin_addr & nmask) | ~nmask;
            mk->sin_family = AF_INET;
            mk->sin_addr = nmask;
            used += 76;
        }
    heap_free(buf);
    *ret = used;
    return 0;
}

static int set_keepalive(SOCKET s, const ULONG *v)
{
    int on = v[0] != 0;
    if (setsockopt(s, SOL_SOCKET, 0x0008, (const char *)&on, 4)) return -1;
    if (on) {
        int idle = (int)(v[1] / 1000), intvl = (int)(v[2] / 1000);
        if (idle < 1) idle = 1;
        if (intvl < 1) intvl = 1;
        setsockopt(s, IPPROTO_TCP, 3, (const char *)&idle, 4);
        setsockopt(s, IPPROTO_TCP, 17, (const char *)&intvl, 4);
    }
    return 0;
}

EXPORT int WSAIoctl(SOCKET s, DWORD code, void *in, DWORD in_len, void *out, DWORD out_len, DWORD *ret,
                    WSAOVERLAPPED *ov, LPWSAOVERLAPPED_COMPLETION_ROUTINE cr)
{
    if (!ready()) return SOCKET_ERROR;
    (void)cr;
    DWORD dummy;
    if (!ret) ret = &dummy;
    *ret = 0;
    int e = 0;
    switch (code) {
    case FIONBIO:
        if (!in || in_len < 4) return ws_set(WSAEFAULT);
        return ioctlsocket(s, (LONG)code, (ULONG *)in);
    case FIONREAD: case SIOCATMARK:
        if (!out || out_len < 4) return ws_set(WSAEFAULT);
        if (ioctlsocket(s, (LONG)code, (ULONG *)out)) return SOCKET_ERROR;
        *ret = 4;
        break;
    case SIO_GET_EXTENSION_FUNCTION_POINTER: {
        if (!in || in_len < sizeof(GUID) || !out || out_len < sizeof(void *)) return ws_set(WSAEFAULT);
        const GUID *g = in;
        void *fn = NULL;
        if (guid_eq(g, &guid_acceptex)) fn = (void *)AcceptEx;
        else if (guid_eq(g, &guid_getsockaddrs)) fn = (void *)GetAcceptExSockaddrs;
        else if (guid_eq(g, &guid_transmitfile)) fn = (void *)TransmitFile;
        else if (guid_eq(g, &guid_connectex)) fn = (void *)ws_ConnectEx;
        else if (guid_eq(g, &guid_disconnectex)) fn = (void *)ws_DisconnectEx;
        else if (guid_eq(g, &guid_recvmsg)) fn = (void *)ws_WSARecvMsg;
        else if (guid_eq(g, &guid_sendmsg)) fn = (void *)WSASendMsg;
        if (!fn) return ws_set(WSAEINVAL);
        *(void **)out = fn;
        *ret = sizeof(void *);
        break;
    }
    case SIO_KEEPALIVE_VALS:
        if (!in || in_len < 12) return ws_set(WSAEFAULT);
        if (set_keepalive(s, in)) return SOCKET_ERROR;
        break;
    case SIO_UDP_CONNRESET: case SIO_UDP_NETRESET: case SIO_LOOPBACK_FAST_PATH: case SIO_TCP_SET_ACK_FREQUENCY: {
        wb_afd_info i;
        if ((e = ws_info(s, &i))) return ws_set(e);
        break;
    }
    case SIO_BASE_HANDLE: case SIO_BSP_HANDLE: case SIO_BSP_HANDLE_SELECT: case SIO_BSP_HANDLE_POLL: {
        wb_afd_info i;
        if ((e = ws_info(s, &i))) return ws_set(e);
        if (!out || out_len < sizeof(SOCKET)) return ws_set(WSAEFAULT);
        *(SOCKET *)out = s;
        *ret = sizeof(SOCKET);
        break;
    }
    case SIO_ADDRESS_LIST_QUERY: {
        wb_afd_info i;
        if ((e = ws_info(s, &i))) return ws_set(e);
        if ((e = address_list(i.family, out, out_len, ret))) return ws_set(e);
        break;
    }
    case SIO_GET_INTERFACE_LIST:
        if (!out) return ws_set(WSAEFAULT);
        if ((e = interface_list(out, out_len, ret))) return ws_set(e);
        break;
    case SIO_ROUTING_INTERFACE_QUERY: {
        if (!in || in_len < 16 || !out) return ws_set(WSAEFAULT);
        wb_net_route r;
        ULONG got;
        NTSTATUS st = NtWbNetInfo(WB_NET_BEST_ROUTE, in, in_len, &r, sizeof r, &got);
        if (!NT_SUCCESS(st)) return ws_fail(st);
        if (out_len < r.source_len) { *ret = r.source_len; return ws_set(WSAEFAULT); }
        memcpy(out, r.source, r.source_len);
        *ret = r.source_len;
        break;
    }
    case SIO_IDEAL_SEND_BACKLOG_QUERY:
        if (!out || out_len < 4) return ws_set(WSAEFAULT);
        *(ULONG *)out = 0x10000;
        *ret = 4;
        break;
    case SIO_ADDRESS_LIST_CHANGE:
        /* the address list never changes here: an overlapped request just stays pending */
        if (ov) { ov->Internal = (ULONG_PTR)STATUS_PENDING; return ws_set(WSA_IO_PENDING); }
        return ws_set(WSAEWOULDBLOCK);
    default:
        return ws_set(WSAEOPNOTSUPP);
    }
    if (ov) {
        ov->Internal = 0;
        ov->InternalHigh = *ret;
    }
    return 0;
}

/* ---- select / poll ---- */

#define FD_SETSIZE 64
typedef struct { UINT fd_count; SOCKET fd_array[FD_SETSIZE]; } fd_set;
struct timeval { LONG tv_sec, tv_usec; };

EXPORT int __WSAFDIsSet(SOCKET s, fd_set *set)
{
    for (UINT i = 0; i < set->fd_count; i++) if (set->fd_array[i] == s) return 1;
    return 0;
}

EXPORT int select(int nfds, fd_set *rd, fd_set *wr, fd_set *ex, const struct timeval *tv)
{
    (void)nfds;
    if (!ready()) return SOCKET_ERROR;
    UINT nr = rd ? rd->fd_count : 0, nw = wr ? wr->fd_count : 0, ne = ex ? ex->fd_count : 0;
    UINT total = nr + nw + ne;
    LARGE_INTEGER t, *pt = NULL;
    if (tv) {
        if (tv->tv_sec < 0 || tv->tv_usec < 0) return ws_set(WSAEINVAL);
        t.QuadPart = -((int64_t)tv->tv_sec * 10000000 + (int64_t)tv->tv_usec * 10);
        pt = &t;
    }
    if (!total) {
        return ws_set(WSAEINVAL);                      /* Windows refuses three empty sets */
    }
    wb_sock_pollfd *p = heap_zalloc(total * sizeof *p);
    if (!p) return ws_set(WSAENOBUFS);
    UINT k = 0;
    for (UINT i = 0; i < nr; i++, k++) { p[k].handle = rd->fd_array[i]; p[k].events = WB_POLLRDNORM | WB_POLLCONNFAIL; }
    for (UINT i = 0; i < nw; i++, k++) { p[k].handle = wr->fd_array[i]; p[k].events = WB_POLLWRNORM | WB_POLLCONNFAIL; }
    for (UINT i = 0; i < ne; i++, k++) { p[k].handle = ex->fd_array[i]; p[k].events = WB_POLLRDBAND | WB_POLLCONNFAIL; }
    ULONG n = 0;
    NTSTATUS st = NtWbSockPoll(p, total, pt, &n);
    if (!NT_SUCCESS(st)) { heap_free(p); return ws_fail(st); }
    for (UINT i = 0; i < total; i++)
        if (p[i].revents & WB_POLLNVAL) { heap_free(p); return ws_set(WSAENOTSOCK); }
    int count = 0;
    k = 0;
    if (rd) {
        UINT o = 0;
        for (UINT i = 0; i < nr; i++, k++) {
            int16_t r = p[k].revents;
            if (!(r & WB_POLLCONNFAIL) && (r & (WB_POLLRDNORM | WB_POLLHUP | WB_POLLERR))) rd->fd_array[o++] = p[k].handle;
        }
        rd->fd_count = o;
        count += (int)o;
    }
    if (wr) {
        UINT o = 0;
        for (UINT i = 0; i < nw; i++, k++) if (p[k].revents & WB_POLLWRNORM) wr->fd_array[o++] = p[k].handle;
        wr->fd_count = o;
        count += (int)o;
    }
    if (ex) {
        UINT o = 0;
        for (UINT i = 0; i < ne; i++, k++) if (p[k].revents & (WB_POLLRDBAND | WB_POLLCONNFAIL)) ex->fd_array[o++] = p[k].handle;
        ex->fd_count = o;
        count += (int)o;
    }
    heap_free(p);
    return count;
}

typedef struct { SOCKET fd; short events, revents; } WSAPOLLFD;

EXPORT int WSAPoll(WSAPOLLFD *fds, ULONG n, int timeout)
{
    if (!ready()) return SOCKET_ERROR;
    if (!fds && n) return ws_set(WSAEFAULT);
    if (!n) return ws_set(WSAEINVAL);
    for (ULONG i = 0; i < n; i++)
        if (fds[i].events & ~(WB_POLLRDNORM | WB_POLLRDBAND | WB_POLLPRI | WB_POLLWRNORM | WB_POLLWRBAND))
            return ws_set(WSAEINVAL);
    LARGE_INTEGER t, *pt = NULL;
    if (timeout >= 0) { t.QuadPart = -(int64_t)timeout * 10000; pt = &t; }
    ULONG ready_n = 0;
    NTSTATUS st = NtWbSockPoll(fds, n, pt, &ready_n);
    if (!NT_SUCCESS(st)) return ws_fail(st);
    return (int)ready_n;
}

/* ---- events ---- */

#define WSA_INFINITE 0xFFFFFFFF

EXPORT HANDLE WSACreateEvent(void) { return CreateEventW(NULL, TRUE, FALSE, NULL); }
EXPORT BOOL   WSACloseEvent(HANDLE e) { if (!CloseHandle(e)) { ws_set(WSA_INVALID_HANDLE); return FALSE; } return TRUE; }
EXPORT BOOL   WSASetEvent(HANDLE e) { if (!SetEvent(e)) { ws_set(WSA_INVALID_HANDLE); return FALSE; } return TRUE; }
EXPORT BOOL   WSAResetEvent(HANDLE e) { if (!ResetEvent(e)) { ws_set(WSA_INVALID_HANDLE); return FALSE; } return TRUE; }

EXPORT DWORD WSAWaitForMultipleEvents(DWORD n, const HANDLE *evs, BOOL all, DWORD ms, BOOL alertable)
{
    return WaitForMultipleObjectsEx(n, evs, all, ms, alertable);
}

EXPORT int WSAEventSelect(SOCKET s, HANDLE ev, LONG mask)
{
    if (!ready()) return SOCKET_ERROR;
    wb_afd_event_select e = { ev, (ULONG)mask };
    NTSTATUS st = ws_ioctl(s, WB_AFD_EVENT_SELECT, &e, sizeof e, NULL, 0, NULL);
    return NT_SUCCESS(st) ? 0 : ws_fail(st);
}

EXPORT int WSAEnumNetworkEvents(SOCKET s, HANDLE ev, wb_afd_events *out)
{
    if (!ready()) return SOCKET_ERROR;
    if (!out) return ws_set(WSAEFAULT);
    NTSTATUS st = ws_ioctl(s, WB_AFD_ENUM_EVENTS, &ev, sizeof ev, out, sizeof *out, NULL);
    return NT_SUCCESS(st) ? 0 : ws_fail(st);
}

EXPORT int WSAAsyncSelect(SOCKET s, HWND hwnd, UINT msg, LONG mask)
{
    if (!ready()) return SOCKET_ERROR;
    wb_afd_async_select a = { (HANDLE)hwnd, msg, (ULONG)mask, s };
    NTSTATUS st = ws_ioctl(s, WB_AFD_ASYNC_SELECT, &a, sizeof a, NULL, 0, NULL);
    return NT_SUCCESS(st) ? 0 : ws_fail(st);
}

/* ---- misc ---- */

EXPORT int WSADuplicateSocketW(SOCKET s, DWORD pid, WSAPROTOCOL_INFOW *info)
{
    (void)s; (void)pid; (void)info;
    return ws_set(WSAEINVAL);                          /* sockets don't cross processes yet */
}

EXPORT int WSADuplicateSocketA(SOCKET s, DWORD pid, WSAPROTOCOL_INFOA *info)
{
    (void)s; (void)pid; (void)info;
    return ws_set(WSAEINVAL);
}

static int enum_protocols(const int *wanted, WSAPROTOCOL_INFOW *out, DWORD *len, int ansi)
{
    static const int all[][3] = {
        { AF_INET, SOCK_STREAM, IPPROTO_TCP }, { AF_INET, SOCK_DGRAM, IPPROTO_UDP },
        { AF_INET6, SOCK_STREAM, IPPROTO_TCP }, { AF_INET6, SOCK_DGRAM, IPPROTO_UDP },
    };
    int n = 0;
    for (int i = 0; i < 4; i++) {
        int ok = !wanted;
        for (const int *w = wanted; w && *w; w++) if (*w == all[i][2]) ok = 1;
        if (ok) n++;
    }
    DWORD each = ansi ? sizeof(WSAPROTOCOL_INFOA) : sizeof(WSAPROTOCOL_INFOW);
    if (!len) return ws_set(WSAEFAULT);
    if (!out || *len < n * each) { *len = n * each; return ws_set(WSAENOBUFS); }
    BYTE *p = (BYTE *)out;
    for (int i = 0; i < 4; i++) {
        int ok = !wanted;
        for (const int *w = wanted; w && *w; w++) if (*w == all[i][2]) ok = 1;
        if (!ok) continue;
        WSAPROTOCOL_INFOW w;
        ws_fill_protocol(&w, all[i][0], all[i][1], all[i][2]);
        if (ansi) protocol_w_to_a(&w, (WSAPROTOCOL_INFOA *)p);
        else memcpy(p, &w, sizeof w);
        p += each;
    }
    return n;
}

EXPORT int WSAEnumProtocolsW(int *protocols, WSAPROTOCOL_INFOW *out, DWORD *len)
{
    return enum_protocols(protocols, out, len, 0);
}

EXPORT int WSAEnumProtocolsA(int *protocols, WSAPROTOCOL_INFOA *out, DWORD *len)
{
    return enum_protocols(protocols, (WSAPROTOCOL_INFOW *)out, len, 1);
}

EXPORT BOOL WSAIsBlocking(void) { return FALSE; }
EXPORT int  WSACancelBlockingCall(void) { return 0; }
