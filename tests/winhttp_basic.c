/* winhttp_basic.c - WinHTTP against a tiny HTTP server on loopback: GET
 * with Content-Length, chunked body, body until close, POST echo, a
 * redirect followed and one not followed, custom and numeric header
 * queries, 404, and the async mode with its status callback. Output must
 * match tests/expected/winhttp_basic.out.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <winhttp.h>
#include "testlib.h"

TESTLIB_CRT

static int t_memeq(const char *a, const char *b, int n) { while (n--) if (*a++ != *b++) return 0; return 1; }
static int t_has(const char *s, int n, const char *w)
{
    int k = (int)t_strlen(w);
    for (int i = 0; i + k <= n; i++) if (t_memeq(s + i, w, k)) return 1;
    return 0;
}

static SOCKET lsock;
static USHORT port;

static void send_str(SOCKET s, const char *p) { send(s, p, (int)t_strlen(p), 0); }

/* one request per connection; the path picks the answer */
static DWORD WINAPI server(void *arg)
{
    (void)arg;
    for (;;) {
        SOCKET c = accept(lsock, NULL, NULL);
        if (c == INVALID_SOCKET) return 0;
        static char req[8192];
        int n = 0;
        for (;;) {                                  /* headers, then the body Content-Length says */
            int r = recv(c, req + n, (int)sizeof req - 1 - n, 0);
            if (r <= 0) break;
            n += r;
            req[n] = 0;
            int end = -1;
            for (int i = 0; i + 3 < n; i++) if (t_memeq(req + i, "\r\n\r\n", 4)) { end = i + 4; break; }
            if (end < 0) continue;
            int cl = 0;
            for (int i = 0; i < end; i++)
                if (t_memeq(req + i, "Content-Length: ", 16)) { for (int j = i + 16; req[j] >= '0' && req[j] <= '9'; j++) cl = cl * 10 + req[j] - '0'; }
            if (n >= end + cl) break;
        }
        if (t_memeq(req, "GET /plain ", 11)) {
            send_str(c, "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nX-Test: one\r\nX-Test: two\r\nContent-Length: 5\r\n\r\nhello");
        } else if (t_memeq(req, "GET /chunked ", 13)) {
            send_str(c, "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n4\r\nwiki\r\n5\r\npedia\r\nE\r\n in\r\n\r\nchunks.\r\n0\r\n\r\n");
        } else if (t_memeq(req, "GET /close ", 11)) {
            send_str(c, "HTTP/1.1 200 OK\r\n\r\nuntil the connection closes");
        } else if (t_memeq(req, "POST /echo ", 11)) {
            int b = 0;
            for (int i = 0; i + 3 < n; i++) if (t_memeq(req + i, "\r\n\r\n", 4)) { b = i + 4; break; }
            char hdr[128] = "HTTP/1.1 201 Created\r\nContent-Length: ";
            int k = (int)t_strlen(hdr), len = n - b;
            char num[8];
            int d = 0;
            do { num[d++] = (char)('0' + len % 10); len /= 10; } while (len);
            while (d) hdr[k++] = num[--d];
            hdr[k] = 0;
            send_str(c, hdr);
            send_str(c, t_has(req, b, "User-Agent: wbtest") ? "\r\nX-Agent: yes\r\n\r\n" : "\r\nX-Agent: no\r\n\r\n");
            send(c, req + b, n - b, 0);
        } else if (t_memeq(req, "GET /moved ", 11)) {
            send_str(c, "HTTP/1.1 302 Found\r\nLocation: /plain\r\nContent-Length: 0\r\n\r\n");
        } else {
            send_str(c, "HTTP/1.1 404 Not Found\r\nContent-Length: 9\r\n\r\nnot found");
        }
        shutdown(c, SD_SEND);
        closesocket(c);
    }
}

static HINTERNET ses, con;

static HINTERNET get(const WCHAR *path)
{
    HINTERNET r = WinHttpOpenRequest(con, L"GET", path, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
    if (r && WinHttpSendRequest(r, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(r, NULL))
        return r;
    return r;
}

static DWORD status_of(HINTERNET r)
{
    DWORD st = 0, len = sizeof st;
    WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &st, &len,
                        WINHTTP_NO_HEADER_INDEX);
    return st;
}

/* the whole body, read in small pieces */
static int body(HINTERNET r, char *out, int cap)
{
    int n = 0;
    for (;;) {
        DWORD avail = 0, got = 0;
        if (!WinHttpQueryDataAvailable(r, &avail) || !avail) break;
        if (avail > 3) avail = 3;
        if (n + (int)avail > cap) break;
        if (!WinHttpReadData(r, out + n, avail, &got) || !got) break;
        n += (int)got;
    }
    out[n] = 0;
    return n;
}

/* ---- async ---- */
static HANDLE done;
static char abuf[64], abody[64];
static int an, astage;
static DWORD aerr;

static void CALLBACK cb(HINTERNET h, DWORD_PTR ctx, DWORD status, void *info, DWORD len)
{
    (void)ctx;
    switch (status) {
    case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
        astage |= 1;
        WinHttpReceiveResponse(h, NULL);
        break;
    case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE:
        astage |= 2;
        WinHttpQueryDataAvailable(h, NULL);
        break;
    case WINHTTP_CALLBACK_STATUS_DATA_AVAILABLE:
        astage |= 4;
        if (*(DWORD *)info == 0) { SetEvent(done); break; }
        WinHttpReadData(h, abuf, sizeof abuf, NULL);
        break;
    case WINHTTP_CALLBACK_STATUS_READ_COMPLETE:
        astage |= 8;
        for (DWORD i = 0; i < len && an < 60; i++) abody[an++] = ((char *)info)[i];
        WinHttpQueryDataAvailable(h, NULL);
        break;
    case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR:
        aerr = ((WINHTTP_ASYNC_RESULT *)info)->dwError;
        SetEvent(done);
        break;
    }
}

void start(void)
{
    WSADATA wd;
    WSAStartup(MAKEWORD(2, 2), &wd);
    lsock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bind(lsock, (struct sockaddr *)&a, sizeof a);
    listen(lsock, 8);
    int alen = sizeof a;
    getsockname(lsock, (struct sockaddr *)&a, &alen);
    port = ntohs(a.sin_port);
    CloseHandle(CreateThread(NULL, 0, server, NULL, 0, NULL));

    ses = WinHttpOpen(L"wbtest", WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    t_check(ses != NULL, "WinHttpOpen", GetLastError());
    con = WinHttpConnect(ses, L"127.0.0.1", port, 0);
    t_check(con != NULL, "WinHttpConnect", GetLastError());

    char buf[256];
    WCHAR w[64];
    DWORD len;

    HINTERNET r = get(L"/plain");
    t_check(status_of(r) == 200, "GET /plain status 200", status_of(r));
    len = sizeof w;
    BOOL ok = WinHttpQueryHeaders(r, WINHTTP_QUERY_CONTENT_TYPE, WINHTTP_HEADER_NAME_BY_INDEX, w, &len, WINHTTP_NO_HEADER_INDEX);
    t_check(ok && len == 10 * sizeof(WCHAR) && w[0] == 't' && w[9] == 'n', "Content-Type text/plain", len);
    DWORD idx = 0;
    len = sizeof w;
    ok = WinHttpQueryHeaders(r, WINHTTP_QUERY_CUSTOM, L"x-test", w, &len, &idx);
    t_check(ok && w[0] == 'o' && idx == 1, "custom header, first", idx);
    len = sizeof w;
    ok = WinHttpQueryHeaders(r, WINHTTP_QUERY_CUSTOM, L"X-Test", w, &len, &idx);
    t_check(ok && w[0] == 't' && idx == 2, "custom header, second by index", idx);
    len = sizeof w;
    ok = WinHttpQueryHeaders(r, WINHTTP_QUERY_CUSTOM, L"X-Test", w, &len, &idx);
    t_check(!ok && GetLastError() == ERROR_WINHTTP_HEADER_NOT_FOUND, "custom header, none left", GetLastError());
    len = 0;
    ok = WinHttpQueryHeaders(r, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX, NULL, &len, WINHTTP_NO_HEADER_INDEX);
    t_check(!ok && GetLastError() == ERROR_INSUFFICIENT_BUFFER && len > 40, "raw headers size query", len);
    int n = body(r, buf, 200);
    t_check(n == 5 && t_memeq(buf, "hello", 5), "Content-Length body", n);
    WinHttpCloseHandle(r);

    r = get(L"/chunked");
    n = body(r, buf, 200);
    t_check(n == 23 && t_memeq(buf, "wikipedia in\r\n\r\nchunks.", 23), "chunked body", n);
    WinHttpCloseHandle(r);

    r = get(L"/close");
    n = body(r, buf, 200);
    t_check(n == 27 && t_memeq(buf, "until the connection closes", 27), "body until close", n);
    WinHttpCloseHandle(r);

    r = WinHttpOpenRequest(con, L"POST", L"/echo", NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
    static char data[] = "payload=1";
    ok = WinHttpSendRequest(r, L"Content-Type: application/x-www-form-urlencoded\r\n", (DWORD)-1, data, 9, 9, 0);
    t_check(ok, "POST send", GetLastError());
    ok = WinHttpReceiveResponse(r, NULL);
    t_check(ok && status_of(r) == 201, "POST status 201", status_of(r));
    len = sizeof w;
    ok = WinHttpQueryHeaders(r, WINHTTP_QUERY_CUSTOM, L"X-Agent", w, &len, WINHTTP_NO_HEADER_INDEX);
    t_check(ok && w[0] == 'y', "User-Agent from WinHttpOpen sent", w[0]);
    n = body(r, buf, 200);
    t_check(n == 9 && t_memeq(buf, "payload=1", 9), "POST body echoed", n);
    WinHttpCloseHandle(r);

    r = get(L"/moved");
    t_check(status_of(r) == 200, "redirect followed", status_of(r));
    len = sizeof w;
    ok = WinHttpQueryOption(r, WINHTTP_OPTION_URL, w, &len);
    t_check(ok && len >= 7 * sizeof(WCHAR) && w[len / sizeof(WCHAR) - 1] == 'n', "URL after redirect ends in /plain", len);
    n = body(r, buf, 200);
    t_check(n == 5, "redirect target body", n);
    WinHttpCloseHandle(r);

    r = WinHttpOpenRequest(con, L"GET", L"/moved", NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
    DWORD v = WINHTTP_DISABLE_REDIRECTS;
    WinHttpSetOption(r, WINHTTP_OPTION_DISABLE_FEATURE, &v, sizeof v);
    WinHttpSendRequest(r, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
    WinHttpReceiveResponse(r, NULL);
    t_check(status_of(r) == 302, "redirect not followed when disabled", status_of(r));
    len = sizeof w;
    ok = WinHttpQueryHeaders(r, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX, w, &len, WINHTTP_NO_HEADER_INDEX);
    t_check(ok && w[0] == '/' && w[1] == 'p', "Location header", len);
    WinHttpCloseHandle(r);

    r = get(L"/nothing");
    t_check(status_of(r) == 404, "404", status_of(r));
    len = sizeof w;
    ok = WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_TEXT, WINHTTP_HEADER_NAME_BY_INDEX, w, &len, WINHTTP_NO_HEADER_INDEX);
    t_check(ok && len == 9 * sizeof(WCHAR) && w[0] == 'N', "status text", len);
    WinHttpCloseHandle(r);

    HINTERNET bad = WinHttpConnect(ses, L"127.0.0.1", 1, 0);
    r = WinHttpOpenRequest(bad, L"GET", L"/", NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
    ok = WinHttpSendRequest(r, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
    t_check(!ok && GetLastError() == ERROR_WINHTTP_CANNOT_CONNECT, "closed port: cannot connect", GetLastError());
    WinHttpCloseHandle(r);
    WinHttpCloseHandle(bad);

    /* async */
    done = CreateEventW(NULL, TRUE, FALSE, NULL);
    HINTERNET as = WinHttpOpen(L"wbtest", WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS,
                               WINHTTP_FLAG_ASYNC);
    WinHttpSetStatusCallback(as, cb, WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS, 0);
    HINTERNET ac = WinHttpConnect(as, L"127.0.0.1", port, 0);
    r = WinHttpOpenRequest(ac, L"GET", L"/chunked", NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
    ok = WinHttpSendRequest(r, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
    t_check(ok, "async send started", GetLastError());
    DWORD wr = WaitForSingleObject(done, 10000);
    t_check(wr == WAIT_OBJECT_0 && !aerr, "async request finished", aerr);
    t_check(astage == 15, "async: send, headers, data, read callbacks", astage);
    t_check(an == 23 && t_memeq(abody, "wikipedia in", 12), "async chunked body", an);
    WinHttpCloseHandle(r);
    WinHttpCloseHandle(ac);
    WinHttpCloseHandle(as);

    WinHttpCloseHandle(con);
    WinHttpCloseHandle(ses);
    closesocket(lsock);
    ExitProcess(t_failures ? 1 : 0);
}
