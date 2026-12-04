/* afd_poll.c - IOCTL_AFD_POLL on a \Device\Afd\Mio handle, the way mio
 * (Tokio) and libuv's uv_poll drive sockets: completions on a port,
 * ACCEPT, RECEIVE, SEND at once, cancel, DISCONNECT, LOCAL_CLOSE, and a
 * zero timeout. Output must match tests/expected/afd_poll.out.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <winternl.h>
#include "testlib.h"

TESTLIB_CRT

#define IOCTL_AFD_POLL 0x00012024
#define AFD_POLL_RECEIVE     0x0001
#define AFD_POLL_SEND        0x0004
#define AFD_POLL_DISCONNECT  0x0008
#define AFD_POLL_ABORT       0x0010
#define AFD_POLL_LOCAL_CLOSE 0x0020
#define AFD_POLL_ACCEPT      0x0080
#define SIO_BASE_HANDLE_     0x48000022

typedef struct { HANDLE handle; ULONG events; NTSTATUS status; } POLL_HANDLE;
typedef struct { LARGE_INTEGER timeout; ULONG count; ULONG exclusive; POLL_HANDLE h[1]; } POLL_INFO;

NTSTATUS NTAPI NtCancelIoFileEx(HANDLE, PIO_STATUS_BLOCK, PIO_STATUS_BLOCK);

static HANDLE afd, port;
static POLL_INFO info;
static IO_STATUS_BLOCK iosb;
static OVERLAPPED ov;

static HANDLE base(SOCKET s)
{
    SOCKET b = INVALID_SOCKET;
    DWORD got = 0;
    WSAIoctl(s, SIO_BASE_HANDLE_, NULL, 0, &b, sizeof b, &got, NULL, NULL);
    return (HANDLE)b;
}

static NTSTATUS poll(SOCKET s, ULONG events, LONGLONG timeout)
{
    info.timeout.QuadPart = timeout;
    info.count = 1;
    info.exclusive = FALSE;
    info.h[0].handle = base(s);
    info.h[0].events = events;
    info.h[0].status = 0;
    return NtDeviceIoControlFile(afd, NULL, NULL, &ov, &iosb, IOCTL_AFD_POLL, &info, sizeof info, &info, sizeof info);
}

/* 1 = our poll completed through the port */
static int completion(DWORD ms)
{
    DWORD bytes;
    ULONG_PTR key;
    OVERLAPPED *o = NULL;
    GetQueuedCompletionStatus(port, &bytes, &key, &o, ms);
    return o == &ov && key == 7;
}

void start(void)
{
    WSADATA wd;
    WSAStartup(MAKEWORD(2, 2), &wd);

    UNICODE_STRING name;
    RtlInitUnicodeString(&name, L"\\Device\\Afd\\Mio");
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &name, 0, NULL, NULL);
    IO_STATUS_BLOCK io;
    NTSTATUS st = NtCreateFile(&afd, SYNCHRONIZE, &oa, &io, NULL, 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               FILE_OPEN, 0, NULL, 0);
    t_check(st == 0, "open \\Device\\Afd\\Mio", (ULONG)st);
    port = CreateIoCompletionPort(afd, NULL, 7, 0);
    t_check(port != NULL, "AFD handle on a completion port", 0);

    SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in a = { AF_INET, 0, { { { 127, 0, 0, 1 } } }, { 0 } };
    int al = sizeof a;
    bind(ls, (struct sockaddr *)&a, sizeof a);
    listen(ls, 4);
    getsockname(ls, (struct sockaddr *)&a, &al);

    st = poll(ls, AFD_POLL_ACCEPT, 0x7FFFFFFFFFFFFFFFLL);
    t_check(st == STATUS_PENDING, "poll for ACCEPT pends", (ULONG)st);
    SOCKET c = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    connect(c, (struct sockaddr *)&a, sizeof a);
    t_check(completion(5000) && iosb.Status == 0 && info.count == 1 && (info.h[0].events & AFD_POLL_ACCEPT),
            "connect completes it with ACCEPT", info.h[0].events);
    SOCKET s = accept(ls, NULL, NULL);

    st = poll(s, AFD_POLL_RECEIVE, 0x7FFFFFFFFFFFFFFFLL);
    t_check(st == STATUS_PENDING, "poll for RECEIVE pends", (ULONG)st);
    send(c, "hi", 2, 0);
    t_check(completion(5000) && info.count == 1 && info.h[0].events == AFD_POLL_RECEIVE,
            "data completes it with RECEIVE", info.h[0].events);

    st = poll(s, AFD_POLL_SEND, 0x7FFFFFFFFFFFFFFFLL);
    t_check(st == 0 && info.h[0].events == AFD_POLL_SEND, "SEND is ready at once", (ULONG)st);
    t_check(completion(5000), "and still posts a completion", 0);

    char buf[8];
    recv(s, buf, sizeof buf, 0);
    st = poll(s, AFD_POLL_RECEIVE, 0);
    t_check(st == 0 && info.count == 0, "zero timeout answers with no socket ready", info.count);
    completion(5000);

    st = poll(s, AFD_POLL_RECEIVE, 0x7FFFFFFFFFFFFFFFLL);
    IO_STATUS_BLOCK cio;
    NTSTATUS cs = NtCancelIoFileEx(afd, &iosb, &cio);
    t_check(st == STATUS_PENDING && cs == 0, "NtCancelIoFileEx finds the pending poll", (ULONG)cs);
    t_check(completion(5000) && iosb.Status == (NTSTATUS)0xC0000120, "it completes as cancelled", (ULONG)iosb.Status);

    st = poll(s, AFD_POLL_RECEIVE | AFD_POLL_DISCONNECT | AFD_POLL_ABORT, 0x7FFFFFFFFFFFFFFFLL);
    closesocket(c);
    t_check(st == STATUS_PENDING && completion(5000) && (info.h[0].events & AFD_POLL_DISCONNECT),
            "the peer closing gives DISCONNECT", info.h[0].events);

    SOCKET u = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    st = poll(u, AFD_POLL_RECEIVE | AFD_POLL_LOCAL_CLOSE, 0x7FFFFFFFFFFFFFFFLL);
    closesocket(u);
    t_check(st == STATUS_PENDING && completion(5000) && info.h[0].events == AFD_POLL_LOCAL_CLOSE,
            "closing the socket gives LOCAL_CLOSE", info.h[0].events);

    closesocket(s);
    closesocket(ls);
    CloseHandle(port);
    CloseHandle(afd);
    ExitProcess(t_failures != 0);
}
