/* net_basic.c - phase 8c: Winsock over loopback. Blocking TCP, non-blocking
 * with select/WSAPoll, overlapped I/O through a completion port, AcceptEx and
 * ConnectEx, WSAEventSelect, UDP, name resolution, address text and the IP
 * helper's adapter list. Output must match tests/expected/net_basic.out.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>
#include <iphlpapi.h>
#include "testlib.h"

TESTLIB_CRT

static int t_memeq(const char *a, const char *b, int n) { while (n--) if (*a++ != *b++) return 0; return 1; }
static int t_streq(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }

/* a listener on 127.0.0.1, ephemeral port */
static SOCKET listener(USHORT *port)
{
    SOCKET l = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bind(l, (struct sockaddr *)&a, sizeof a);
    listen(l, 8);
    int len = sizeof a;
    getsockname(l, (struct sockaddr *)&a, &len);
    *port = a.sin_port;
    return l;
}

static struct sockaddr_in loopback(USHORT port)
{
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = port;
    return a;
}

static void text(void)
{
    struct in6_addr a6;
    char buf[64];
    t_check(inet_pton(AF_INET6, "2001:db8:0:0:1:0:0:1", &a6) == 1, "inet_pton IPv6", 0);
    t_check(inet_ntop(AF_INET6, &a6, buf, sizeof buf) && t_streq(buf, "2001:db8::1:0:0:1"), "inet_ntop compresses the first longest run", 0);
    inet_pton(AF_INET6, "::ffff:10.1.2.3", &a6);
    t_check(inet_ntop(AF_INET6, &a6, buf, sizeof buf) && t_streq(buf, "::ffff:10.1.2.3"), "inet_ntop IPv4-mapped", 0);
    inet_pton(AF_INET6, "::1", &a6);
    t_check(inet_ntop(AF_INET6, &a6, buf, sizeof buf) && t_streq(buf, "::1"), "inet_ntop ::1", 0);
    struct in_addr a4;
    t_check(inet_pton(AF_INET, "192.168.0.300", &a4) == 0, "inet_pton rejects 300", 0);
    t_check(inet_addr("127.0.0.1") == htonl(0x7F000001), "inet_addr", inet_addr("127.0.0.1"));
    t_check(inet_addr("0x7f.1") == htonl(0x7F000001), "inet_addr classic forms", 0);

    struct sockaddr_in6 s6;
    int len = sizeof s6;
    char str[] = "[fe80::1%3]:8080";
    t_check(WSAStringToAddressA(str, AF_INET6, NULL, (struct sockaddr *)&s6, &len) == 0 &&
            s6.sin6_port == htons(8080) && s6.sin6_scope_id == 3, "WSAStringToAddress [v6%scope]:port", WSAGetLastError());
    DWORD sl = sizeof buf;
    t_check(WSAAddressToStringA((struct sockaddr *)&s6, sizeof s6, NULL, buf, &sl) == 0 && t_streq(buf, "[fe80::1%3]:8080"),
            "WSAAddressToString round trip", WSAGetLastError());
    struct sockaddr_in s4 = loopback(htons(443));
    sl = 4;
    t_check(WSAAddressToStringA((struct sockaddr *)&s4, sizeof s4, NULL, buf, &sl) == SOCKET_ERROR &&
            WSAGetLastError() == WSAEFAULT && sl == 14, "WSAAddressToString: size needed", sl);
}

static void resolve(void)
{
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    int r = getaddrinfo("localhost", "80", &hints, &res);
    t_check(r == 0 && res, "getaddrinfo localhost", (unsigned long long)r);
    if (res) {
        struct sockaddr_in *a = (struct sockaddr_in *)res->ai_addr;
        t_check(res->ai_family == AF_INET && res->ai_addrlen == 16 && a->sin_port == htons(80) &&
                a->sin_addr.s_addr == htonl(INADDR_LOOPBACK), "  127.0.0.1:80", 0);
        freeaddrinfo(res);
    }
    hints.ai_flags = AI_NUMERICHOST;
    hints.ai_family = AF_UNSPEC;
    res = NULL;
    r = getaddrinfo("::1", NULL, &hints, &res);
    t_check(r == 0 && res && res->ai_family == AF_INET6 && res->ai_addrlen == 28, "getaddrinfo numeric ::1", (unsigned long long)r);
    if (res) freeaddrinfo(res);
    r = getaddrinfo("not a host name", NULL, &hints, &res);
    t_check(r == WSAHOST_NOT_FOUND || r == WSANO_DATA, "getaddrinfo numeric-only rejects a name", (unsigned long long)r);

    char host[NI_MAXHOST], serv[NI_MAXSERV];
    struct sockaddr_in a = loopback(htons(443));
    r = getnameinfo((struct sockaddr *)&a, sizeof a, host, sizeof host, serv, sizeof serv, NI_NUMERICHOST | NI_NUMERICSERV);
    t_check(r == 0 && t_streq(host, "127.0.0.1") && t_streq(serv, "443"), "getnameinfo numeric", (unsigned long long)r);
    struct servent *se = getservbyname("http", "tcp");
    t_check(se && se->s_port == htons(80), "getservbyname http", 0);
    struct protoent *pe = getprotobyname("udp");
    t_check(pe && pe->p_proto == IPPROTO_UDP, "getprotobyname udp", 0);
}

static void blocking(void)
{
    USHORT port;
    SOCKET l = listener(&port);
    t_check(l != INVALID_SOCKET && port, "listen on 127.0.0.1:0", WSAGetLastError());
    SOCKET c = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = loopback(port);
    t_check(connect(c, (struct sockaddr *)&a, sizeof a) == 0, "blocking connect", WSAGetLastError());
    struct sockaddr_in peer;
    int len = sizeof peer;
    SOCKET s = accept(l, (struct sockaddr *)&peer, &len);
    t_check(s != INVALID_SOCKET && len == 16 && peer.sin_addr.s_addr == htonl(INADDR_LOOPBACK), "accept", WSAGetLastError());
    struct sockaddr_in local;
    len = sizeof local;
    getsockname(c, (struct sockaddr *)&local, &len);
    t_check(local.sin_port == peer.sin_port, "accept reports the client's port", ntohs(peer.sin_port));

    t_check(send(c, "hello", 5, 0) == 5, "send", WSAGetLastError());
    char buf[64];
    int n = recv(s, buf, sizeof buf, 0);
    t_check(n == 5 && t_memeq(buf, "hello", 5), "recv", (unsigned long long)n);
    send(c, "abcdef", 6, 0);
    n = recv(s, buf, 3, MSG_PEEK);
    t_check(n == 3 && t_memeq(buf, "abc", 3), "MSG_PEEK", (unsigned long long)n);
    n = recv(s, buf, 6, MSG_WAITALL);
    t_check(n == 6 && t_memeq(buf, "abcdef", 6), "MSG_WAITALL", (unsigned long long)n);

    DWORD tmo = 200;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tmo, sizeof tmo);
    n = recv(s, buf, sizeof buf, 0);
    t_check(n == SOCKET_ERROR && WSAGetLastError() == WSAETIMEDOUT, "SO_RCVTIMEO: WSAETIMEDOUT", WSAGetLastError());

    int v = 0;
    len = sizeof v;
    t_check(getsockopt(c, SOL_SOCKET, SO_TYPE, (char *)&v, &len) == 0 && v == SOCK_STREAM, "SO_TYPE", (unsigned long long)v);
    v = 1;
    t_check(setsockopt(c, IPPROTO_TCP, TCP_NODELAY, (const char *)&v, sizeof v) == 0, "TCP_NODELAY", WSAGetLastError());

    shutdown(c, SD_SEND);
    n = recv(s, buf, sizeof buf, 0);
    t_check(n == 0, "shutdown: the peer reads end of stream", (unsigned long long)n);
    closesocket(c);
    closesocket(s);

    /* nobody listens on that port any more */
    closesocket(l);
    c = socket(AF_INET, SOCK_STREAM, 0);
    t_check(connect(c, (struct sockaddr *)&a, sizeof a) == SOCKET_ERROR && WSAGetLastError() == WSAECONNREFUSED,
            "connect to a closed port: WSAECONNREFUSED", WSAGetLastError());
    closesocket(c);
    t_check(closesocket(c) == SOCKET_ERROR && WSAGetLastError() == WSAENOTSOCK, "closesocket twice: WSAENOTSOCK", WSAGetLastError());
}

static void nonblocking(void)
{
    USHORT port;
    SOCKET l = listener(&port);
    u_long on = 1;
    ioctlsocket(l, FIONBIO, &on);
    SOCKET s = accept(l, NULL, NULL);
    t_check(s == INVALID_SOCKET && WSAGetLastError() == WSAEWOULDBLOCK, "non-blocking accept: WSAEWOULDBLOCK", WSAGetLastError());

    SOCKET c = socket(AF_INET, SOCK_STREAM, 0);
    ioctlsocket(c, FIONBIO, &on);
    struct sockaddr_in a = loopback(port);
    int r = connect(c, (struct sockaddr *)&a, sizeof a);
    t_check(r == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK, "non-blocking connect: WSAEWOULDBLOCK", WSAGetLastError());
    fd_set wr;
    FD_ZERO(&wr);
    FD_SET(c, &wr);
    struct timeval tv = { 5, 0 };
    t_check(select(0, NULL, &wr, NULL, &tv) == 1 && FD_ISSET(c, &wr), "select: connected (writable)", 0);

    fd_set rd;
    FD_ZERO(&rd);
    FD_SET(l, &rd);
    t_check(select(0, &rd, NULL, NULL, &tv) == 1, "select: the listener is readable", 0);
    s = accept(l, NULL, NULL);
    t_check(s != INVALID_SOCKET, "accept after select", WSAGetLastError());

    char buf[64];
    t_check(recv(c, buf, sizeof buf, 0) == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK,
            "non-blocking recv: WSAEWOULDBLOCK", WSAGetLastError());
    FD_ZERO(&rd);
    FD_SET(c, &rd);
    struct timeval zero = { 0, 0 };
    t_check(select(0, &rd, NULL, NULL, &zero) == 0, "select: nothing to read yet", 0);
    send(s, "xyz", 3, 0);
    WSAPOLLFD pf = { c, POLLRDNORM, 0 };
    t_check(WSAPoll(&pf, 1, 5000) == 1 && (pf.revents & POLLRDNORM), "WSAPoll: readable", (unsigned long long)pf.revents);
    u_long avail = 0;
    ioctlsocket(c, FIONREAD, &avail);
    t_check(avail == 3, "FIONREAD", avail);
    t_check(recv(c, buf, sizeof buf, 0) == 3, "recv after poll", WSAGetLastError());

    closesocket(s);
    pf.revents = 0;
    WSAPoll(&pf, 1, 5000);
    t_check((pf.revents & (POLLHUP | POLLRDNORM)) != 0, "WSAPoll: the peer closed", (unsigned long long)pf.revents);
    t_check(recv(c, buf, sizeof buf, 0) == 0, "recv: end of stream", WSAGetLastError());
    closesocket(c);
    closesocket(l);
}

static void overlapped(void)
{
    USHORT port;
    SOCKET l = listener(&port);
    SOCKET c = WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, NULL, 0, WSA_FLAG_OVERLAPPED);
    struct sockaddr_in a = loopback(port);
    connect(c, (struct sockaddr *)&a, sizeof a);
    SOCKET s = accept(l, NULL, NULL);

    HANDLE iocp = CreateIoCompletionPort(INVALID_HANDLE_VALUE, NULL, 0, 1);
    t_check(iocp && CreateIoCompletionPort((HANDLE)s, iocp, 77, 0) == iocp, "associate a socket with a port", GetLastError());

    char buf[64];
    WSABUF wb = { sizeof buf, buf };
    WSAOVERLAPPED ov;
    memset(&ov, 0, sizeof ov);
    DWORD got = 0, flags = 0;
    int r = WSARecv(s, &wb, 1, &got, &flags, &ov, NULL);
    t_check(r == SOCKET_ERROR && WSAGetLastError() == WSA_IO_PENDING, "overlapped WSARecv pends", WSAGetLastError());
    send(c, "overlap", 7, 0);
    DWORD bytes = 0;
    ULONG_PTR key = 0;
    LPOVERLAPPED done = NULL;
    BOOL ok = GetQueuedCompletionStatus(iocp, &bytes, &key, &done, 5000);
    t_check(ok && bytes == 7 && key == 77 && done == &ov && t_memeq(buf, "overlap", 7), "completion: bytes, key, OVERLAPPED", bytes);
    t_check(WSAGetOverlappedResult(s, &ov, &got, FALSE, &flags) && got == 7, "WSAGetOverlappedResult", got);

    /* data already there: the completion is still queued */
    send(c, "again", 5, 0);
    Sleep(50);
    memset(&ov, 0, sizeof ov);
    r = WSARecv(s, &wb, 1, &got, &flags, &ov, NULL);
    t_check(r == 0 && got == 5, "WSARecv completes at once", WSAGetLastError());
    ok = GetQueuedCompletionStatus(iocp, &bytes, &key, &done, 5000);
    t_check(ok && bytes == 5 && done == &ov, "  and still posts to the port", bytes);

    /* overlapped WSASend with an event and no port notification (low bit) */
    HANDLE ev = WSACreateEvent();
    memset(&ov, 0, sizeof ov);
    ov.hEvent = (HANDLE)((ULONG_PTR)ev | 1);
    WSABUF sb = { 4, "ping" };
    r = WSASend(s, &sb, 1, &got, 0, &ov, NULL);
    t_check(r == 0 || WSAGetLastError() == WSA_IO_PENDING, "overlapped WSASend", WSAGetLastError());
    t_check(WaitForSingleObject(ev, 5000) == WAIT_OBJECT_0, "  signals its event", 0);
    ok = GetQueuedCompletionStatus(iocp, &bytes, &key, &done, 100);
    t_check(!ok && done == NULL && GetLastError() == WAIT_TIMEOUT, "  and skips the port", GetLastError());
    recv(c, buf, sizeof buf, 0);

    /* cancel a pending receive */
    memset(&ov, 0, sizeof ov);
    WSARecv(s, &wb, 1, &got, &flags, &ov, NULL);
    t_check(CancelIoEx((HANDLE)s, &ov), "CancelIoEx", GetLastError());
    ok = GetQueuedCompletionStatus(iocp, &bytes, &key, &done, 5000);
    t_check(!ok && done == &ov && GetLastError() == ERROR_OPERATION_ABORTED, "cancelled: ERROR_OPERATION_ABORTED", GetLastError());

    PostQueuedCompletionStatus(iocp, 123, 9, NULL);
    ok = GetQueuedCompletionStatus(iocp, &bytes, &key, &done, 5000);
    t_check(ok && bytes == 123 && key == 9 && !done, "PostQueuedCompletionStatus", bytes);

    WSACloseEvent(ev);
    closesocket(c);
    closesocket(s);
    closesocket(l);
    CloseHandle(iocp);
}

static void extensions(void)
{
    USHORT port;
    SOCKET l = listener(&port);
    GUID ga = WSAID_ACCEPTEX, gs = WSAID_GETACCEPTEXSOCKADDRS, gc = WSAID_CONNECTEX;
    LPFN_ACCEPTEX pAcceptEx = NULL;
    LPFN_GETACCEPTEXSOCKADDRS pSockaddrs = NULL;
    LPFN_CONNECTEX pConnectEx = NULL;
    DWORD n = 0;
    WSAIoctl(l, SIO_GET_EXTENSION_FUNCTION_POINTER, &ga, sizeof ga, &pAcceptEx, sizeof pAcceptEx, &n, NULL, NULL);
    WSAIoctl(l, SIO_GET_EXTENSION_FUNCTION_POINTER, &gs, sizeof gs, &pSockaddrs, sizeof pSockaddrs, &n, NULL, NULL);
    WSAIoctl(l, SIO_GET_EXTENSION_FUNCTION_POINTER, &gc, sizeof gc, &pConnectEx, sizeof pConnectEx, &n, NULL, NULL);
    t_check(pAcceptEx && pSockaddrs && pConnectEx, "extension function pointers", 0);
    if (!pAcceptEx || !pSockaddrs || !pConnectEx) return;

    SOCKET acc = WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, NULL, 0, WSA_FLAG_OVERLAPPED);
    char abuf[2 * (sizeof(struct sockaddr_in) + 16) + 16];
    WSAOVERLAPPED aov;
    memset(&aov, 0, sizeof aov);
    aov.hEvent = WSACreateEvent();
    DWORD got = 0;
    BOOL ok = pAcceptEx(l, acc, abuf, 0, sizeof(struct sockaddr_in) + 16, sizeof(struct sockaddr_in) + 16, &got, &aov);
    t_check(!ok && WSAGetLastError() == ERROR_IO_PENDING, "AcceptEx pends", WSAGetLastError());

    SOCKET c = WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, NULL, 0, WSA_FLAG_OVERLAPPED);
    struct sockaddr_in a = loopback(port);
    WSAOVERLAPPED cov;
    memset(&cov, 0, sizeof cov);
    cov.hEvent = WSACreateEvent();
    ok = pConnectEx(c, (struct sockaddr *)&a, sizeof a, NULL, 0, NULL, &cov);
    t_check(!ok && WSAGetLastError() == WSAEINVAL, "ConnectEx needs a bound socket", WSAGetLastError());
    struct sockaddr_in any = loopback(0);
    bind(c, (struct sockaddr *)&any, sizeof any);
    ok = pConnectEx(c, (struct sockaddr *)&a, sizeof a, "first", 5, &got, &cov);
    t_check(ok || WSAGetLastError() == ERROR_IO_PENDING, "ConnectEx with data", WSAGetLastError());
    DWORD flags = 0;
    t_check(WSAGetOverlappedResult(c, &cov, &got, TRUE, &flags) && got == 5, "  connected, data sent", got);
    t_check(WSAGetOverlappedResult(l, &aov, &got, TRUE, &flags), "AcceptEx completes", WSAGetLastError());
    setsockopt(acc, SOL_SOCKET, SO_UPDATE_ACCEPT_CONTEXT, (const char *)&l, sizeof l);
    setsockopt(c, SOL_SOCKET, SO_UPDATE_CONNECT_CONTEXT, NULL, 0);

    struct sockaddr *lo = NULL, *re = NULL;
    int ll = 0, rl = 0;
    pSockaddrs(abuf, 0, sizeof(struct sockaddr_in) + 16, sizeof(struct sockaddr_in) + 16, &lo, &ll, &re, &rl);
    struct sockaddr_in cl;
    int len = sizeof cl;
    getsockname(c, (struct sockaddr *)&cl, &len);
    t_check(ll == 16 && rl == 16 && ((struct sockaddr_in *)lo)->sin_port == port &&
            ((struct sockaddr_in *)re)->sin_port == cl.sin_port, "GetAcceptExSockaddrs", (unsigned long long)rl);
    char buf[16];
    int r = recv(acc, buf, sizeof buf, 0);
    t_check(r == 5 && t_memeq(buf, "first", 5), "the accepted socket reads ConnectEx's data", (unsigned long long)r);

    WSACloseEvent(aov.hEvent);
    WSACloseEvent(cov.hEvent);
    closesocket(c);
    closesocket(acc);
    closesocket(l);
}

static void events(void)
{
    USHORT port;
    SOCKET l = listener(&port);
    HANDLE ev = WSACreateEvent();
    t_check(WSAEventSelect(l, ev, FD_ACCEPT) == 0, "WSAEventSelect FD_ACCEPT", WSAGetLastError());
    SOCKET c = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = loopback(port);
    connect(c, (struct sockaddr *)&a, sizeof a);
    t_check(WSAWaitForMultipleEvents(1, &ev, FALSE, 5000, FALSE) == WSA_WAIT_EVENT_0, "the event fires", 0);
    WSANETWORKEVENTS ne;
    WSAEnumNetworkEvents(l, ev, &ne);
    t_check((ne.lNetworkEvents & FD_ACCEPT) && ne.iErrorCode[FD_ACCEPT_BIT] == 0, "WSAEnumNetworkEvents: FD_ACCEPT", ne.lNetworkEvents);
    SOCKET s = accept(l, NULL, NULL);
    t_check(s != INVALID_SOCKET, "accept", WSAGetLastError());

    HANDLE ev2 = WSACreateEvent();
    WSAEventSelect(s, ev2, FD_READ | FD_CLOSE);
    send(c, "e", 1, 0);
    t_check(WSAWaitForMultipleEvents(1, &ev2, FALSE, 5000, FALSE) == WSA_WAIT_EVENT_0, "FD_READ fires", 0);
    WSAEnumNetworkEvents(s, ev2, &ne);
    t_check(ne.lNetworkEvents == FD_READ, "  only FD_READ", ne.lNetworkEvents);
    char buf[8];
    recv(s, buf, sizeof buf, 0);
    closesocket(c);
    WSAWaitForMultipleEvents(1, &ev2, FALSE, 5000, FALSE);
    WSAEnumNetworkEvents(s, ev2, &ne);
    t_check((ne.lNetworkEvents & FD_CLOSE) && ne.iErrorCode[FD_CLOSE_BIT] == 0, "FD_CLOSE after the peer closes", ne.lNetworkEvents);

    WSACloseEvent(ev);
    WSACloseEvent(ev2);
    closesocket(s);
    closesocket(l);
}

static void udp(void)
{
    SOCKET a = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP), b = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    struct sockaddr_in sa = loopback(0), sb = loopback(0);
    bind(a, (struct sockaddr *)&sa, sizeof sa);
    bind(b, (struct sockaddr *)&sb, sizeof sb);
    int len = sizeof sa;
    getsockname(a, (struct sockaddr *)&sa, &len);
    len = sizeof sb;
    getsockname(b, (struct sockaddr *)&sb, &len);
    t_check(sendto(a, "datagram", 8, 0, (struct sockaddr *)&sb, sizeof sb) == 8, "sendto", WSAGetLastError());
    char buf[4];
    struct sockaddr_in from;
    len = sizeof from;
    int r = recvfrom(b, buf, sizeof buf, 0, (struct sockaddr *)&from, &len);
    t_check(r == SOCKET_ERROR && WSAGetLastError() == WSAEMSGSIZE && t_memeq(buf, "data", 4) && from.sin_port == sa.sin_port,
            "recvfrom into a short buffer: WSAEMSGSIZE, truncated", WSAGetLastError());
    sendto(a, "x", 1, 0, (struct sockaddr *)&sb, sizeof sb);
    r = recvfrom(b, buf, sizeof buf, 0, (struct sockaddr *)&from, &len);
    t_check(r == 1 && buf[0] == 'x', "recvfrom", (unsigned long long)r);
    /* a datagram connect only sets the peer: it succeeds at once, even non-blocking */
    u_long nb = 1;
    ioctlsocket(a, FIONBIO, &nb);
    t_check(connect(a, (struct sockaddr *)&sb, sizeof sb) == 0, "non-blocking UDP connect succeeds at once",
            WSAGetLastError());
    struct sockaddr_in peer;
    len = sizeof peer;
    t_check(getpeername(a, (struct sockaddr *)&peer, &len) == 0 && peer.sin_port == sb.sin_port,
            "getpeername after UDP connect", WSAGetLastError());
    t_check(send(a, "y", 1, 0) == 1, "send on a connected UDP socket", WSAGetLastError());
    len = sizeof from;
    r = recvfrom(b, buf, sizeof buf, 0, (struct sockaddr *)&from, &len);
    t_check(r == 1 && buf[0] == 'y', "recvfrom the connected sender", (unsigned long long)r);
    WSAPROTOCOL_INFOW pi;
    len = sizeof pi;
    t_check(getsockopt(a, SOL_SOCKET, SO_PROTOCOL_INFOW, (char *)&pi, &len) == 0 && pi.iSocketType == SOCK_DGRAM &&
            pi.iProtocol == IPPROTO_UDP && pi.iAddressFamily == AF_INET, "SO_PROTOCOL_INFOW", WSAGetLastError());
    closesocket(a);
    closesocket(b);
}

static void adapters(void)
{
    ULONG size = 0;
    ULONG r = GetAdaptersAddresses(AF_UNSPEC, 0, NULL, NULL, &size);
    t_check(r == ERROR_BUFFER_OVERFLOW && size > 0, "GetAdaptersAddresses: size first", r);
    IP_ADAPTER_ADDRESSES *list = HeapAlloc(GetProcessHeap(), 0, size);
    r = GetAdaptersAddresses(AF_UNSPEC, 0, NULL, list, &size);
    int loop = 0;
    for (IP_ADAPTER_ADDRESSES *a = list; r == 0 && a; a = a->Next)
        if (a->IfType == IF_TYPE_SOFTWARE_LOOPBACK && a->FirstUnicastAddress) loop = 1;
    t_check(r == 0 && loop, "the loopback adapter has an address", r);
    HeapFree(GetProcessHeap(), 0, list);
    DWORD index = 0;
    r = GetBestInterface(htonl(INADDR_LOOPBACK), &index);
    t_check(r == 0 && index != 0, "GetBestInterface 127.0.0.1", r);
    NET_LUID luid;
    DWORD back = 0;
    t_check(ConvertInterfaceIndexToLuid(index, &luid) == 0 && ConvertInterfaceLuidToIndex(&luid, &back) == 0 && back == index,
            "interface index <-> LUID", back);
}

void start(void)
{
    WSADATA wsa;
    SOCKET none = socket(AF_INET, SOCK_STREAM, 0);
    t_check(none == INVALID_SOCKET && WSAGetLastError() == WSANOTINITIALISED, "socket before WSAStartup", WSAGetLastError());
    t_check(WSAStartup(MAKEWORD(2, 2), &wsa) == 0 && wsa.wVersion == 0x0202, "WSAStartup 2.2", wsa.wVersion);
    text();
    resolve();
    blocking();
    nonblocking();
    overlapped();
    extensions();
    events();
    udp();
    adapters();
    WSACleanup();
    t_out(t_failures ? "net_basic: FAILED\n" : "net_basic: all passed\n");
    ExitProcess(t_failures ? 1 : 0);
}
