/* winhttp.c - WinHTTP over our own Winsock and Schannel.
 *
 * Sessions, connections and requests are real handles. A request opens a
 * TCP connection with ws2_32 (GetAddrInfoW, then each address in turn);
 * WINHTTP_FLAG_SECURE wraps it in Schannel from secur32, which checks the
 * server's chain against the host's trust store unless the program set
 * WINHTTP_OPTION_SECURITY_FLAGS to ignore certificate errors. HTTP/1.1
 * only, one request per connection (Connection: close), bodies with
 * Content-Length, chunked or until close. Redirects are followed for
 * GET/HEAD (up to 10) unless WINHTTP_DISABLE_REDIRECTS is set. Proxies
 * are not used: everything goes direct.
 *
 * A session opened with WINHTTP_FLAG_ASYNC runs SendRequest,
 * ReceiveResponse, QueryDataAvailable and ReadData on a worker thread and
 * reports through the status callback, as Windows does; otherwise every
 * call completes before it returns.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "wb/minidll.h"

#define ERROR_INVALID_HANDLE                   6
#define ERROR_NOT_ENOUGH_MEMORY                8
#define ERROR_INSUFFICIENT_BUFFER              122
#define ERROR_IO_PENDING                       997
#define ERROR_WINHTTP_TIMEOUT                  12002
#define ERROR_WINHTTP_INTERNAL_ERROR           12004
#define ERROR_WINHTTP_INVALID_URL              12005
#define ERROR_WINHTTP_UNRECOGNIZED_SCHEME      12006
#define ERROR_WINHTTP_NAME_NOT_RESOLVED        12007
#define ERROR_WINHTTP_INVALID_OPTION           12009
#define ERROR_WINHTTP_OPERATION_CANCELLED      12017
#define ERROR_WINHTTP_INCORRECT_HANDLE_TYPE    12018
#define ERROR_WINHTTP_INCORRECT_HANDLE_STATE   12019
#define ERROR_WINHTTP_CANNOT_CONNECT           12029
#define ERROR_WINHTTP_CONNECTION_ERROR         12030
#define ERROR_WINHTTP_REDIRECT_FAILED          12156
#define ERROR_WINHTTP_HEADER_NOT_FOUND         12150
#define ERROR_WINHTTP_INVALID_SERVER_RESPONSE  12152
#define ERROR_WINHTTP_SECURE_FAILURE           12175
#define ERROR_WINHTTP_AUTODETECTION_FAILED     12180

#define INTERNET_SCHEME_HTTP  1
#define INTERNET_SCHEME_HTTPS 2

#define WINHTTP_FLAG_ASYNC                 0x10000000
#define WINHTTP_FLAG_SECURE                0x00800000
#define WINHTTP_ADDREQ_FLAG_ADD_IF_NEW     0x10000000
#define WINHTTP_ADDREQ_FLAG_ADD            0x20000000
#define WINHTTP_ADDREQ_FLAG_REPLACE        0x80000000

#define WINHTTP_OPTION_CALLBACK            1
#define WINHTTP_OPTION_RESOLVE_TIMEOUT     2
#define WINHTTP_OPTION_CONNECT_TIMEOUT     3
#define WINHTTP_OPTION_SEND_TIMEOUT        5
#define WINHTTP_OPTION_RECEIVE_TIMEOUT     6
#define WINHTTP_OPTION_HANDLE_TYPE         9
#define WINHTTP_OPTION_CONTEXT_VALUE       45
#define WINHTTP_OPTION_SECURITY_FLAGS      31
#define WINHTTP_OPTION_URL                 34
#define WINHTTP_OPTION_USER_AGENT          41
#define WINHTTP_OPTION_DISABLE_FEATURE     63
#define WINHTTP_OPTION_REDIRECT_POLICY     88
#define WINHTTP_DISABLE_REDIRECTS          0x00000002
#define WINHTTP_OPTION_REDIRECT_POLICY_NEVER 0

#define SECURITY_FLAG_IGNORE_UNKNOWN_CA        0x00000100
#define SECURITY_FLAG_IGNORE_CERT_DATE_INVALID 0x00002000
#define SECURITY_FLAG_IGNORE_CERT_CN_INVALID   0x00001000
#define SECURITY_FLAG_IGNORE_CERT_WRONG_USAGE  0x00000200

#define WINHTTP_QUERY_CONTENT_TYPE         1
#define WINHTTP_QUERY_CONTENT_LENGTH       5
#define WINHTTP_QUERY_STATUS_CODE          19
#define WINHTTP_QUERY_STATUS_TEXT          20
#define WINHTTP_QUERY_RAW_HEADERS          21
#define WINHTTP_QUERY_RAW_HEADERS_CRLF     22
#define WINHTTP_QUERY_VERSION              18
#define WINHTTP_QUERY_LOCATION             33
#define WINHTTP_QUERY_CUSTOM               65535
#define WINHTTP_QUERY_FLAG_REQUEST_HEADERS 0x80000000
#define WINHTTP_QUERY_FLAG_NUMBER          0x20000000

#define WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING     0x00000800
#define WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE  0x00020000
#define WINHTTP_CALLBACK_STATUS_DATA_AVAILABLE     0x00040000
#define WINHTTP_CALLBACK_STATUS_READ_COMPLETE      0x00080000
#define WINHTTP_CALLBACK_STATUS_WRITE_COMPLETE     0x00100000
#define WINHTTP_CALLBACK_STATUS_REQUEST_ERROR      0x00200000
#define WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE 0x00400000

#define API_RECEIVE_RESPONSE   1
#define API_QUERY_DATA_AVAILABLE 2
#define API_READ_DATA          3
#define API_WRITE_DATA         4
#define API_SEND_REQUEST       5

typedef void (__stdcall *STATUS_CALLBACK)(void *h, DWORD_PTR ctx, DWORD status, void *info, DWORD len);
#define INVALID_CALLBACK ((STATUS_CALLBACK)(LONG_PTR)-1)

/* ---------------- imports ---------------- */

typedef UINT_PTR SOCKET;
#define INVALID_SOCKET ((SOCKET)~0)
typedef struct addrinfoW {
    int ai_flags, ai_family, ai_socktype, ai_protocol;
    size_t ai_addrlen;
    WCHAR *ai_canonname;
    void *ai_addr;
    struct addrinfoW *ai_next;
} ADDRINFOW;
IMPORT int    WSAStartup(WORD, void *);
IMPORT int    WSAGetLastError(void);
IMPORT int    GetAddrInfoW(LPCWSTR, LPCWSTR, const ADDRINFOW *, ADDRINFOW **);
IMPORT void   FreeAddrInfoW(ADDRINFOW *);
IMPORT SOCKET socket(int, int, int);
IMPORT int    connect(SOCKET, const void *, int);
IMPORT int    send(SOCKET, const char *, int, int);
IMPORT int    recv(SOCKET, char *, int, int);
IMPORT int    closesocket(SOCKET);
IMPORT int    setsockopt(SOCKET, int, int, const char *, int);
#define SOL_SOCKET  0xffff
#define SO_SNDTIMEO 0x1005
#define SO_RCVTIMEO 0x1006
#define WSAETIMEDOUT 10060

typedef LONG SECURITY_STATUS;
typedef struct { ULONG_PTR dwLower, dwUpper; } SecHandle;
typedef struct { ULONG cbBuffer, BufferType; void *pvBuffer; } SecBuffer;
typedef struct { ULONG ulVersion, cBuffers; SecBuffer *pBuffers; } SecBufferDesc;
typedef struct {
    DWORD dwVersion, cCreds;
    const void **paCred;
    void *hRootStore;
    DWORD cMappers;
    void **aphMappers;
    DWORD cSupportedAlgs;
    DWORD *palgSupportedAlgs;
    DWORD grbitEnabledProtocols, dwMinimumCipherStrength, dwMaximumCipherStrength, dwSessionLifespan, dwFlags, dwCredFormat;
} SCHANNEL_CRED;
typedef struct { ULONG cbHeader, cbTrailer, cbMaximumMessage, cBuffers, cbBlockSize; } STREAM_SIZES;
IMPORT SECURITY_STATUS AcquireCredentialsHandleW(WCHAR *, WCHAR *, ULONG, void *, void *, void *, void *, SecHandle *, LARGE_INTEGER *);
IMPORT SECURITY_STATUS InitializeSecurityContextW(SecHandle *, SecHandle *, WCHAR *, ULONG, ULONG, ULONG, SecBufferDesc *, ULONG,
                                                  SecHandle *, SecBufferDesc *, ULONG *, LARGE_INTEGER *);
IMPORT SECURITY_STATUS QueryContextAttributesW(SecHandle *, ULONG, void *);
IMPORT SECURITY_STATUS EncryptMessage(SecHandle *, ULONG, SecBufferDesc *, ULONG);
IMPORT SECURITY_STATUS DecryptMessage(SecHandle *, SecBufferDesc *, ULONG, ULONG *);
IMPORT SECURITY_STATUS FreeContextBuffer(void *);
IMPORT SECURITY_STATUS DeleteSecurityContext(SecHandle *);
IMPORT SECURITY_STATUS FreeCredentialsHandle(SecHandle *);
#define SEC_E_OK                 0
#define SEC_I_CONTINUE_NEEDED    ((SECURITY_STATUS)0x00090312)
#define SEC_I_CONTEXT_EXPIRED    ((SECURITY_STATUS)0x00090317)
#define SEC_E_INCOMPLETE_MESSAGE ((SECURITY_STATUS)0x80090318)
#define SECBUFFER_EMPTY  0
#define SECBUFFER_DATA   1
#define SECBUFFER_TOKEN  2
#define SECBUFFER_EXTRA  5
#define SECBUFFER_STREAM_TRAILER 6
#define SECBUFFER_STREAM_HEADER  7
#define SECBUFFER_VERSION 0
#define SECPKG_CRED_OUTBOUND 2
#define SECPKG_ATTR_STREAM_SIZES 4
#define SCHANNEL_CRED_VERSION 4
#define SCH_CRED_MANUAL_CRED_VALIDATION 0x00000008
#define SCH_CRED_NO_DEFAULT_CREDS       0x00000010
#define ISC_REQ_FLAGS (0x4 | 0x8 | 0x10 | 0x100 | 0x8000)   /* sequence, replay, confidentiality, allocate memory, stream */

IMPORT HANDLE CreateThread(void *, SIZE_T, DWORD (__stdcall *)(void *), void *, DWORD, DWORD *);
IMPORT BOOL   CloseHandle(HANDLE);
IMPORT void   InitializeCriticalSection(void *);
IMPORT void   EnterCriticalSection(void *);
IMPORT void   LeaveCriticalSection(void *);

/* ---------------- handles ---------------- */

enum { H_SESSION = 0x57485331, H_CONNECT, H_REQUEST };
enum { TYPE_SESSION = 1, TYPE_CONNECT = 2, TYPE_REQUEST = 3 };   /* WINHTTP_HANDLE_TYPE_* */

typedef struct handle handle;
struct handle {
    DWORD          magic;
    LONG           refs;
    handle        *parent;
    DWORD          flags;              /* session: WINHTTP_FLAG_ASYNC; request: WINHTTP_FLAG_SECURE */
    DWORD_PTR      ctx;
    STATUS_CALLBACK cb;
    DWORD          cb_mask;
    int            to_connect, to_send, to_recv;   /* ms */
    DWORD          sec_flags, no_redirect;
    char          *agent;              /* session */
    WCHAR         *host;               /* connect, and request after a redirect */
    WORD           port;
    /* request */
    char          *verb, *path;
    char          *hdrs;               /* request headers "Name: value\r\n"... */
    char          *body;               /* optional data from SendRequest */
    DWORD          body_len, total_len, written;
    SOCKET         sock;
    int            tls;                /* Schannel context live */
    SecHandle      cred, sctx;
    STREAM_SIZES   sizes;
    BYTE          *enc;                /* received, not decrypted yet */
    DWORD          enc_len, enc_cap;
    BYTE          *pbuf;               /* plain bytes not consumed yet */
    DWORD          p_pos, p_len, p_cap;
    int            eof;
    char          *resp;               /* raw response headers, CRLF separated, ending in CRLFCRLF */
    DWORD          status;
    int            chunked, until_close;
    uint64_t       remaining;          /* Content-Length left, or of the current chunk */
    int            body_done;
};

static handle *new_handle(DWORD kind, handle *parent)
{
    handle *h = heap_zalloc(sizeof *h);
    if (!h) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
    h->magic = kind;
    h->refs = 1;
    h->parent = parent;
    h->sock = INVALID_SOCKET;
    h->to_connect = 60000;
    h->to_send = 30000;
    h->to_recv = 30000;
    if (parent) {
        h->ctx = parent->ctx;
        h->cb = parent->cb;
        h->cb_mask = parent->cb_mask;
        h->to_connect = parent->to_connect;
        h->to_send = parent->to_send;
        h->to_recv = parent->to_recv;
        h->sec_flags = parent->sec_flags;
        h->no_redirect = parent->no_redirect;
    }
    return h;
}

static handle *check(void *p, DWORD kind)
{
    handle *h = p;
    if (!h || h->magic < H_SESSION || h->magic > H_REQUEST) { SetLastError(ERROR_INVALID_HANDLE); return NULL; }
    if (kind && h->magic != kind) { SetLastError(ERROR_WINHTTP_INCORRECT_HANDLE_TYPE); return NULL; }
    return h;
}

static handle *session_of(handle *h)
{
    while (h && h->magic != H_SESSION) h = h->parent;
    return h;
}

static int is_async(handle *h) { handle *s = session_of(h); return s && (s->flags & WINHTTP_FLAG_ASYNC); }

static void notify(handle *h, DWORD status, void *info, DWORD len)
{
    if (h->cb && h->cb != INVALID_CALLBACK && (h->cb_mask & status)) h->cb(h, h->ctx, status, info, len);
}

/* ---------------- strings ---------------- */

static char *dup_n(const char *s, size_t n)
{
    char *d = heap_alloc(n + 1);
    if (d) { memcpy(d, s, n); d[n] = 0; }
    return d;
}

static char *wide_to_utf8(const WCHAR *w, int n)
{
    if (!w) return dup_n("", 0);
    if (n < 0) n = (int)wcslen(w);
    int need = WideCharToMultiByte(65001, 0, w, n, NULL, 0, NULL, NULL);
    char *s = heap_alloc((SIZE_T)need + 1);
    if (!s) return NULL;
    WideCharToMultiByte(65001, 0, w, n, s, need, NULL, NULL);
    s[need] = 0;
    return s;
}

static WCHAR *wdup_n(const WCHAR *s, size_t n)
{
    WCHAR *d = heap_alloc((n + 1) * sizeof(WCHAR));
    if (d) { memcpy(d, s, n * sizeof(WCHAR)); d[n] = 0; }
    return d;
}

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

static int ieq_n(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++) if (lower((unsigned char)a[i]) != lower((unsigned char)b[i])) return 0;
    return 1;
}

static char *cat(char *a, const char *b, size_t bn)
{
    size_t an = a ? strlen(a) : 0;
    char *d = heap_alloc(an + bn + 1);
    if (!d) return a;
    if (an) memcpy(d, a, an);
    memcpy(d + an, b, bn);
    d[an + bn] = 0;
    heap_free(a);
    return d;
}

static void utoa10(uint64_t v, char *out)
{
    char t[24];
    int n = 0;
    do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    for (int i = 0; i < n; i++) out[i] = t[n - 1 - i];
    out[n] = 0;
}

/* ---------------- handles: open and close ---------------- */

EXPORT void *WinHttpOpen(LPCWSTR agent, DWORD access, LPCWSTR proxy, LPCWSTR bypass, DWORD flags)
{
    (void)access; (void)proxy; (void)bypass;
    static int wsa;
    if (!wsa) { BYTE data[512]; WSAStartup(0x202, data); wsa = 1; }
    handle *h = new_handle(H_SESSION, NULL);
    if (!h) return NULL;
    h->flags = flags & WINHTTP_FLAG_ASYNC;
    h->agent = agent ? wide_to_utf8(agent, -1) : NULL;
    return h;
}

EXPORT void *WinHttpConnect(void *session, LPCWSTR server, WORD port, DWORD reserved)
{
    (void)reserved;
    handle *s = check(session, H_SESSION);
    if (!s) return NULL;
    if (!server || !server[0]) { SetLastError(ERROR_WINHTTP_INVALID_URL); return NULL; }
    handle *h = new_handle(H_CONNECT, s);
    if (!h) return NULL;
    h->host = wdup_n(server, wcslen(server));
    h->port = port;
    __atomic_add_fetch(&s->refs, 1, __ATOMIC_SEQ_CST);
    return h;
}

EXPORT void *WinHttpOpenRequest(void *connect, LPCWSTR verb, LPCWSTR object, LPCWSTR version,
                                LPCWSTR referrer, LPCWSTR *types, DWORD flags)
{
    (void)version; (void)types;
    handle *c = check(connect, H_CONNECT);
    if (!c) return NULL;
    handle *h = new_handle(H_REQUEST, c);
    if (!h) return NULL;
    h->flags = flags & WINHTTP_FLAG_SECURE;
    h->host = wdup_n(c->host, wcslen(c->host));
    h->port = c->port ? c->port : (flags & WINHTTP_FLAG_SECURE) ? 443 : 80;
    h->verb = verb && verb[0] ? wide_to_utf8(verb, -1) : dup_n("GET", 3);
    h->path = object && object[0] ? wide_to_utf8(object, -1) : dup_n("/", 1);
    if (h->path[0] != '/' && !ieq_n(h->path, "http", 4)) {
        char *p = dup_n("/", 1);
        h->path = cat(p, h->path, strlen(h->path));
    }
    if (referrer && referrer[0]) {
        char *r = wide_to_utf8(referrer, -1);
        h->hdrs = cat(h->hdrs, "Referer: ", 9);
        h->hdrs = cat(h->hdrs, r, strlen(r));
        h->hdrs = cat(h->hdrs, "\r\n", 2);
        heap_free(r);
    }
    __atomic_add_fetch(&c->refs, 1, __ATOMIC_SEQ_CST);
    return h;
}

static void conn_close(handle *h)
{
    if (h->tls) {
        DeleteSecurityContext(&h->sctx);
        FreeCredentialsHandle(&h->cred);
        h->tls = 0;
    }
    if (h->sock != INVALID_SOCKET) closesocket(h->sock);
    h->sock = INVALID_SOCKET;
    h->enc_len = h->p_len = h->p_pos = 0;
    h->eof = 0;
}

static void release(handle *h)
{
    if (__atomic_sub_fetch(&h->refs, 1, __ATOMIC_SEQ_CST)) return;
    handle *parent = h->parent;
    conn_close(h);
    heap_free(h->agent); heap_free(h->host); heap_free(h->verb); heap_free(h->path);
    heap_free(h->hdrs); heap_free(h->body); heap_free(h->enc); heap_free(h->pbuf); heap_free(h->resp);
    heap_free(h);
    if (parent) release(parent);
}

EXPORT BOOL WinHttpCloseHandle(void *p)
{
    handle *h = check(p, 0);
    if (!h) return FALSE;
    notify(h, WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING, &p, sizeof p);
    h->magic = 0;
    release(h);
    return TRUE;
}

/* ---------------- options ---------------- */

EXPORT STATUS_CALLBACK WinHttpSetStatusCallback(void *p, STATUS_CALLBACK cb, DWORD mask, DWORD_PTR reserved)
{
    (void)reserved;
    handle *h = check(p, 0);
    if (!h) return INVALID_CALLBACK;
    STATUS_CALLBACK old = h->cb;
    h->cb = cb;
    h->cb_mask = mask;
    return old;
}

EXPORT BOOL WinHttpSetTimeouts(void *p, int resolve, int conn, int snd, int rcv)
{
    handle *h = check(p, 0);
    if (!h) return FALSE;
    if (resolve < -1 || conn < -1 || snd < -1 || rcv < -1) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    h->to_connect = conn;
    h->to_send = snd;
    h->to_recv = rcv;
    return TRUE;
}

EXPORT BOOL WinHttpSetOption(void *p, DWORD option, LPVOID buf, DWORD len)
{
    handle *h = p;
    if (!h && option != WINHTTP_OPTION_CALLBACK) { SetLastError(ERROR_INVALID_HANDLE); return FALSE; }
    if (h && !check(h, 0)) return FALSE;
    DWORD v = buf && len >= 4 ? *(DWORD *)buf : 0;
    switch (option) {
    case WINHTTP_OPTION_CONTEXT_VALUE:
        if (len < sizeof(DWORD_PTR)) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
        h->ctx = *(DWORD_PTR *)buf;
        return TRUE;
    case WINHTTP_OPTION_CONNECT_TIMEOUT: h->to_connect = (int)v; return TRUE;
    case WINHTTP_OPTION_SEND_TIMEOUT:    h->to_send = (int)v; return TRUE;
    case WINHTTP_OPTION_RECEIVE_TIMEOUT: h->to_recv = (int)v; return TRUE;
    case WINHTTP_OPTION_SECURITY_FLAGS:  h->sec_flags = v; return TRUE;
    case WINHTTP_OPTION_REDIRECT_POLICY: h->no_redirect = v == WINHTTP_OPTION_REDIRECT_POLICY_NEVER; return TRUE;
    case WINHTTP_OPTION_DISABLE_FEATURE: if (v & WINHTTP_DISABLE_REDIRECTS) h->no_redirect = 1; return TRUE;
    case WINHTTP_OPTION_USER_AGENT:
        if (h->magic == H_SESSION) { heap_free(h->agent); h->agent = wide_to_utf8(buf, (int)(len / sizeof(WCHAR))); }
        return TRUE;
    default:
        return TRUE;                        /* accepted and ignored, like most of what Windows tunes here */
    }
}

EXPORT BOOL WinHttpQueryOption(void *p, DWORD option, LPVOID buf, DWORD *len)
{
    handle *h = check(p, 0);
    if (!h || !len) return FALSE;
    DWORD_PTR v;
    DWORD n = sizeof(DWORD);
    switch (option) {
    case WINHTTP_OPTION_CONTEXT_VALUE: v = h->ctx; n = sizeof(DWORD_PTR); break;
    case WINHTTP_OPTION_HANDLE_TYPE:   v = h->magic - H_SESSION + 1; break;
    case WINHTTP_OPTION_CONNECT_TIMEOUT: v = (DWORD)h->to_connect; break;
    case WINHTTP_OPTION_SEND_TIMEOUT:    v = (DWORD)h->to_send; break;
    case WINHTTP_OPTION_RECEIVE_TIMEOUT: v = (DWORD)h->to_recv; break;
    case WINHTTP_OPTION_SECURITY_FLAGS:  v = h->sec_flags; break;
    case WINHTTP_OPTION_URL: {
        if (h->magic != H_REQUEST) { SetLastError(ERROR_WINHTTP_INCORRECT_HANDLE_TYPE); return FALSE; }
        char port[8];
        utoa10(h->port, port);
        char *u = dup_n(h->flags & WINHTTP_FLAG_SECURE ? "https://" : "http://", h->flags & WINHTTP_FLAG_SECURE ? 8 : 7);
        char *host = wide_to_utf8(h->host, -1);
        u = cat(u, host, strlen(host));
        heap_free(host);
        if (h->port != ((h->flags & WINHTTP_FLAG_SECURE) ? 443 : 80)) { u = cat(u, ":", 1); u = cat(u, port, strlen(port)); }
        u = cat(u, h->path, strlen(h->path));
        int need = MultiByteToWideChar(65001, 0, u, -1, NULL, 0);
        if (!buf || *len < (DWORD)need * sizeof(WCHAR)) {
            *len = (DWORD)need * sizeof(WCHAR);
            heap_free(u);
            SetLastError(ERROR_INSUFFICIENT_BUFFER);
            return FALSE;
        }
        MultiByteToWideChar(65001, 0, u, -1, buf, need);
        *len = (DWORD)(need - 1) * sizeof(WCHAR);
        heap_free(u);
        return TRUE;
    }
    default:
        SetLastError(ERROR_WINHTTP_INVALID_OPTION);
        return FALSE;
    }
    if (!buf || *len < n) { *len = n; SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
    if (n == sizeof(DWORD)) *(DWORD *)buf = (DWORD)v; else *(DWORD_PTR *)buf = v;
    *len = n;
    return TRUE;
}

/* ---------------- request headers ---------------- */

/* drop every "name:" line from a header block */
static void remove_header(char **block, const char *name, size_t nlen)
{
    if (!*block) return;
    char *s = *block, *out = s;
    while (*s) {
        char *e = s;
        while (*e && *e != '\n') e++;
        if (*e) e++;
        int hit = (size_t)(e - s) > nlen && ieq_n(s, name, nlen) && s[nlen] == ':';
        if (!hit) { memmove(out, s, (size_t)(e - s)); out += e - s; }
        s = e;
    }
    *out = 0;
}

static int has_header(const char *block, const char *name, size_t nlen)
{
    for (const char *s = block; s && *s;) {
        if (ieq_n(s, name, nlen) && s[nlen] == ':') return 1;
        while (*s && *s != '\n') s++;
        if (*s) s++;
    }
    return 0;
}

static BOOL add_headers(handle *h, LPCWSTR headers, DWORD len, DWORD flags)
{
    if (!headers) return TRUE;
    char *all = wide_to_utf8(headers, len == (DWORD)-1 || len == 0 ? -1 : (int)len);
    if (!all) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return FALSE; }
    char *s = all;
    while (*s) {
        char *e = s;
        while (*e && *e != '\r' && *e != '\n') e++;
        char *colon = s;
        while (colon < e && *colon != ':') colon++;
        if (colon < e && colon > s) {
            size_t nlen = (size_t)(colon - s);
            char *v = colon + 1;
            while (v < e && *v == ' ') v++;
            int exists = has_header(h->hdrs, s, nlen);
            if (!(flags & WINHTTP_ADDREQ_FLAG_ADD_IF_NEW) || !exists) {
                if (flags & WINHTTP_ADDREQ_FLAG_REPLACE) remove_header(&h->hdrs, s, nlen);
                if (!(flags & WINHTTP_ADDREQ_FLAG_REPLACE) || v < e) {
                    h->hdrs = cat(h->hdrs, s, nlen);
                    h->hdrs = cat(h->hdrs, ": ", 2);
                    h->hdrs = cat(h->hdrs, v, (size_t)(e - v));
                    h->hdrs = cat(h->hdrs, "\r\n", 2);
                }
            }
        }
        s = e;
        while (*s == '\r' || *s == '\n') s++;
    }
    heap_free(all);
    return TRUE;
}

EXPORT BOOL WinHttpAddRequestHeaders(void *req, LPCWSTR headers, DWORD len, DWORD flags)
{
    handle *h = check(req, H_REQUEST);
    if (!h) return FALSE;
    return add_headers(h, headers, len, flags);
}

/* ---------------- transport ---------------- */

static DWORD net_error(void)
{
    return WSAGetLastError() == WSAETIMEDOUT ? ERROR_WINHTTP_TIMEOUT : ERROR_WINHTTP_CONNECTION_ERROR;
}

static int send_all(handle *h, const BYTE *p, DWORD n)
{
    while (n) {
        int r = send(h->sock, (const char *)p, n > 0x10000 ? 0x10000 : (int)n, 0);
        if (r <= 0) return 0;
        p += r;
        n -= (DWORD)r;
    }
    return 1;
}

/* more ciphertext (TLS) or plaintext (plain) from the socket; 0 = closed */
static int net_recv(handle *h, BYTE *buf, DWORD cap)
{
    int r = recv(h->sock, (char *)buf, (int)cap, 0);
    return r < 0 ? -1 : r;
}

static int enc_grow(handle *h, DWORD need)
{
    if (h->enc_cap >= need) return 1;
    DWORD cap = need < 0x4000 ? 0x4000 : need * 2;
    BYTE *n = heap_alloc(cap);
    if (!n) return 0;
    if (h->enc_len) memcpy(n, h->enc, h->enc_len);
    heap_free(h->enc);
    h->enc = n;
    h->enc_cap = cap;
    return 1;
}

static int tls_handshake(handle *h)
{
    SCHANNEL_CRED sc;
    memset(&sc, 0, sizeof sc);
    sc.dwVersion = SCHANNEL_CRED_VERSION;
    sc.dwFlags = SCH_CRED_NO_DEFAULT_CREDS;
    if (h->sec_flags & (SECURITY_FLAG_IGNORE_UNKNOWN_CA | SECURITY_FLAG_IGNORE_CERT_DATE_INVALID |
                        SECURITY_FLAG_IGNORE_CERT_CN_INVALID | SECURITY_FLAG_IGNORE_CERT_WRONG_USAGE))
        sc.dwFlags |= SCH_CRED_MANUAL_CRED_VALIDATION;
    static WCHAR unisp[] = L"Microsoft Unified Security Protocol Provider";
    if (AcquireCredentialsHandleW(NULL, unisp, SECPKG_CRED_OUTBOUND, NULL, &sc, NULL, NULL, &h->cred, NULL) != SEC_E_OK)
        return 0;
    int first = 1;
    h->enc_len = 0;
    for (;;) {
        SecBuffer ib[2] = { { h->enc_len, SECBUFFER_TOKEN, h->enc }, { 0, SECBUFFER_EMPTY, NULL } };
        SecBuffer ob[1] = { { 0, SECBUFFER_TOKEN, NULL } };
        SecBufferDesc id = { SECBUFFER_VERSION, 2, ib }, od = { SECBUFFER_VERSION, 1, ob };
        ULONG attr = 0;
        SECURITY_STATUS st = InitializeSecurityContextW(&h->cred, first ? NULL : &h->sctx, h->host, ISC_REQ_FLAGS, 0, 0,
                                                        first ? NULL : &id, 0, &h->sctx, &od, &attr, NULL);
        if (first) h->tls = 1;
        first = 0;
        if (ob[0].pvBuffer && ob[0].cbBuffer) {
            int ok = send_all(h, ob[0].pvBuffer, ob[0].cbBuffer);
            FreeContextBuffer(ob[0].pvBuffer);
            if (!ok) return 0;
        }
        if (st == SEC_E_INCOMPLETE_MESSAGE || (st == SEC_I_CONTINUE_NEEDED && ib[1].BufferType != SECBUFFER_EXTRA)) {
            if (st == SEC_I_CONTINUE_NEEDED) h->enc_len = 0;
            if (!enc_grow(h, h->enc_len + 0x4000)) return 0;
            int r = net_recv(h, h->enc + h->enc_len, h->enc_cap - h->enc_len);
            if (r <= 0) return 0;
            h->enc_len += (DWORD)r;
            continue;
        }
        if (st == SEC_I_CONTINUE_NEEDED) {          /* extra: the next message is already here */
            memmove(h->enc, h->enc + h->enc_len - ib[1].cbBuffer, ib[1].cbBuffer);
            h->enc_len = ib[1].cbBuffer;
            continue;
        }
        if (st != SEC_E_OK) return 0;
        if (ib[1].BufferType == SECBUFFER_EXTRA) {
            memmove(h->enc, h->enc + h->enc_len - ib[1].cbBuffer, ib[1].cbBuffer);
            h->enc_len = ib[1].cbBuffer;
        } else {
            h->enc_len = 0;
        }
        return QueryContextAttributesW(&h->sctx, SECPKG_ATTR_STREAM_SIZES, &h->sizes) == SEC_E_OK;
    }
}

static int write_bytes(handle *h, const BYTE *p, DWORD n)
{
    if (!h->tls) return send_all(h, p, n);
    DWORD max = h->sizes.cbMaximumMessage ? h->sizes.cbMaximumMessage : 16384;
    BYTE *rec = heap_alloc(h->sizes.cbHeader + max + h->sizes.cbTrailer);
    if (!rec) return 0;
    while (n) {
        DWORD k = n < max ? n : max;
        memcpy(rec + h->sizes.cbHeader, p, k);
        SecBuffer b[4] = { { h->sizes.cbHeader, SECBUFFER_STREAM_HEADER, rec }, { k, SECBUFFER_DATA, rec + h->sizes.cbHeader },
                           { h->sizes.cbTrailer, SECBUFFER_STREAM_TRAILER, rec + h->sizes.cbHeader + k }, { 0, SECBUFFER_EMPTY, NULL } };
        SecBufferDesc d = { SECBUFFER_VERSION, 4, b };
        if (EncryptMessage(&h->sctx, 0, &d, 0) != SEC_E_OK ||
            !send_all(h, rec, b[0].cbBuffer + b[1].cbBuffer + b[2].cbBuffer)) { heap_free(rec); return 0; }
        p += k;
        n -= k;
    }
    heap_free(rec);
    return 1;
}

static int pbuf_append(handle *h, const BYTE *p, DWORD n)
{
    if (h->p_pos && h->p_pos == h->p_len) h->p_pos = h->p_len = 0;
    if (h->p_len + n > h->p_cap) {
        if (h->p_pos) { memmove(h->pbuf, h->pbuf + h->p_pos, h->p_len - h->p_pos); h->p_len -= h->p_pos; h->p_pos = 0; }
        if (h->p_len + n > h->p_cap) {
            DWORD cap = (h->p_len + n) * 2 < 0x8000 ? 0x8000 : (h->p_len + n) * 2;
            BYTE *b = heap_alloc(cap);
            if (!b) return 0;
            if (h->p_len) memcpy(b, h->pbuf, h->p_len);
            heap_free(h->pbuf);
            h->pbuf = b;
            h->p_cap = cap;
        }
    }
    memcpy(h->pbuf + h->p_len, p, n);
    h->p_len += n;
    return 1;
}

/* more plain bytes into pbuf: 1 got some, 0 end of stream, -1 error */
static int fill(handle *h)
{
    if (h->eof) return 0;
    if (!h->tls) {
        BYTE tmp[0x800];
        int r = net_recv(h, tmp, sizeof tmp);
        if (r < 0) return -1;
        if (r == 0) { h->eof = 1; return 0; }
        return pbuf_append(h, tmp, (DWORD)r) ? 1 : -1;
    }
    for (;;) {
        if (h->enc_len) {
            SecBuffer b[4] = { { h->enc_len, SECBUFFER_DATA, h->enc }, { 0, SECBUFFER_EMPTY, NULL },
                               { 0, SECBUFFER_EMPTY, NULL }, { 0, SECBUFFER_EMPTY, NULL } };
            SecBufferDesc d = { SECBUFFER_VERSION, 4, b };
            SECURITY_STATUS st = DecryptMessage(&h->sctx, &d, 0, NULL);
            if (st == SEC_E_OK || st == SEC_I_CONTEXT_EXPIRED) {
                DWORD got = 0, extra = 0;
                for (int i = 0; i < 4; i++) {
                    if (b[i].BufferType == SECBUFFER_DATA && b[i].cbBuffer) {
                        if (!pbuf_append(h, b[i].pvBuffer, b[i].cbBuffer)) return -1;
                        got += b[i].cbBuffer;
                    }
                    if (b[i].BufferType == SECBUFFER_EXTRA) extra = b[i].cbBuffer;
                }
                if (extra) memmove(h->enc, h->enc + h->enc_len - extra, extra);
                h->enc_len = extra;
                if (st == SEC_I_CONTEXT_EXPIRED) { h->eof = 1; return got ? 1 : 0; }
                if (got) return 1;
                continue;                       /* a record without data (session ticket...) */
            }
            if (st != SEC_E_INCOMPLETE_MESSAGE) return -1;
        }
        if (!enc_grow(h, h->enc_len + 0x4000)) return -1;
        int r = net_recv(h, h->enc + h->enc_len, h->enc_cap - h->enc_len);
        if (r < 0) return -1;
        if (r == 0) { h->eof = 1; return 0; }
        h->enc_len += (DWORD)r;
    }
}

static DWORD resolve_and_connect(handle *h)
{
    WCHAR port[8];
    char a[8];
    utoa10(h->port, a);
    for (int i = 0; i < 8; i++) port[i] = (WCHAR)(unsigned char)a[i];
    ADDRINFOW hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_socktype = 1;                  /* SOCK_STREAM */
    hints.ai_protocol = 6;
    const WCHAR *host = h->host;
    WCHAR *strip = NULL;
    if (host[0] == '[') {                   /* [v6] */
        size_t n = wcslen(host);
        strip = wdup_n(host + 1, n >= 2 && host[n - 1] == ']' ? n - 2 : n - 1);
        host = strip;
    }
    int r = GetAddrInfoW(host, port, &hints, &res);
    heap_free(strip);
    if (r || !res) return ERROR_WINHTTP_NAME_NOT_RESOLVED;
    DWORD err = ERROR_WINHTTP_CANNOT_CONNECT;
    for (ADDRINFOW *ai = res; ai; ai = ai->ai_next) {
        SOCKET s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (s == INVALID_SOCKET) continue;
        if (connect(s, ai->ai_addr, (int)ai->ai_addrlen) == 0) { h->sock = s; err = 0; break; }
        if (WSAGetLastError() == WSAETIMEDOUT) err = ERROR_WINHTTP_TIMEOUT;
        closesocket(s);
    }
    FreeAddrInfoW(res);
    if (err) return err;
    DWORD to = h->to_send > 0 ? (DWORD)h->to_send : 0;
    setsockopt(h->sock, SOL_SOCKET, SO_SNDTIMEO, (const char *)&to, 4);
    to = h->to_recv > 0 ? (DWORD)h->to_recv : 0;
    setsockopt(h->sock, SOL_SOCKET, SO_RCVTIMEO, (const char *)&to, 4);
    if ((h->flags & WINHTTP_FLAG_SECURE) && !tls_handshake(h)) { conn_close(h); return ERROR_WINHTTP_SECURE_FAILURE; }
    return 0;
}

/* ---------------- request and response ---------------- */

static DWORD send_head(handle *h)
{
    conn_close(h);
    heap_free(h->resp);
    h->resp = NULL;
    h->status = 0;
    h->body_done = 0;
    h->written = 0;
    DWORD err = resolve_and_connect(h);
    if (err) return err;
    char *req = dup_n(h->verb, strlen(h->verb));
    req = cat(req, " ", 1);
    req = cat(req, h->path, strlen(h->path));
    req = cat(req, " HTTP/1.1\r\n", 11);
    if (!has_header(h->hdrs, "Host", 4)) {
        char *host = wide_to_utf8(h->host, -1);
        req = cat(req, "Host: ", 6);
        req = cat(req, host, strlen(host));
        heap_free(host);
        if (h->port != ((h->flags & WINHTTP_FLAG_SECURE) ? 443 : 80)) {
            char p[8];
            utoa10(h->port, p);
            req = cat(req, ":", 1);
            req = cat(req, p, strlen(p));
        }
        req = cat(req, "\r\n", 2);
    }
    handle *s = session_of(h);
    if (s && s->agent && s->agent[0] && !has_header(h->hdrs, "User-Agent", 10)) {
        req = cat(req, "User-Agent: ", 12);
        req = cat(req, s->agent, strlen(s->agent));
        req = cat(req, "\r\n", 2);
    }
    if (h->total_len || h->body_len || (!ieq_n(h->verb, "GET", 4) && !ieq_n(h->verb, "HEAD", 5))) {
        if (!has_header(h->hdrs, "Content-Length", 14)) {
            char n[24];
            utoa10(h->total_len > h->body_len ? h->total_len : h->body_len, n);
            req = cat(req, "Content-Length: ", 16);
            req = cat(req, n, strlen(n));
            req = cat(req, "\r\n", 2);
        }
    }
    req = cat(req, "Connection: close\r\n", 19);
    if (h->hdrs) req = cat(req, h->hdrs, strlen(h->hdrs));
    req = cat(req, "\r\n", 2);
    int ok = req && write_bytes(h, (const BYTE *)req, (DWORD)strlen(req));
    heap_free(req);
    if (ok && h->body_len) ok = write_bytes(h, (const BYTE *)h->body, h->body_len);
    if (!ok) { conn_close(h); return net_error(); }
    h->written = h->body_len;
    return 0;
}

static const char *find_resp_header(handle *h, const char *name, size_t nlen, DWORD index, size_t *vlen)
{
    if (!h->resp) return NULL;
    const char *s = h->resp;
    while (*s && *s != '\n') s++;           /* the status line */
    if (*s) s++;
    DWORD seen = 0;
    while (*s && *s != '\r') {
        const char *e = s;
        while (*e && *e != '\r') e++;
        if ((size_t)(e - s) > nlen && ieq_n(s, name, nlen) && s[nlen] == ':' && seen++ == index) {
            const char *v = s + nlen + 1;
            while (v < e && (*v == ' ' || *v == '\t')) v++;
            const char *ve = e;
            while (ve > v && (ve[-1] == ' ' || ve[-1] == '\t')) ve--;
            *vlen = (size_t)(ve - v);
            return v;
        }
        s = e;
        if (*s == '\r') s++;
        if (*s == '\n') s++;
    }
    return NULL;
}

static uint64_t parse_u64(const char *s, size_t n, int base, int *ok)
{
    uint64_t v = 0;
    size_t i = 0;
    *ok = 0;
    for (; i < n; i++) {
        int c = lower((unsigned char)s[i]), d;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (base == 16 && c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else break;
        v = v * (uint64_t)base + (uint64_t)d;
        *ok = 1;
    }
    return v;
}

/* a CRLF-terminated line from the plain stream (without the CRLF) */
static int read_line(handle *h, char **line, size_t *n)
{
    for (;;) {
        for (DWORD i = h->p_pos; i < h->p_len; i++) {
            if (h->pbuf[i] == '\n') {
                *line = (char *)h->pbuf + h->p_pos;
                *n = i - h->p_pos;
                if (*n && (*line)[*n - 1] == '\r') (*n)--;
                h->p_pos = i + 1;
                return 1;
            }
        }
        int r = fill(h);
        if (r <= 0) return 0;
    }
}

static DWORD read_head(handle *h)
{
    for (;;) {                              /* 1xx answers come before the real one */
        heap_free(h->resp);
        h->resp = NULL;
        char *line;
        size_t n;
        if (!read_line(h, &line, &n)) return h->eof ? ERROR_WINHTTP_INVALID_SERVER_RESPONSE : net_error();
        if (n < 12 || !ieq_n(line, "HTTP/", 5)) return ERROR_WINHTTP_INVALID_SERVER_RESPONSE;
        h->resp = dup_n(line, n);
        h->resp = cat(h->resp, "\r\n", 2);
        const char *sp = line;
        while (sp < line + n && *sp != ' ') sp++;
        int ok;
        h->status = (DWORD)parse_u64(sp + 1, (size_t)(line + n - sp - 1), 10, &ok);
        if (!ok) return ERROR_WINHTTP_INVALID_SERVER_RESPONSE;
        for (;;) {
            if (!read_line(h, &line, &n)) return ERROR_WINHTTP_INVALID_SERVER_RESPONSE;
            if (!n) break;
            h->resp = cat(h->resp, line, n);
            h->resp = cat(h->resp, "\r\n", 2);
        }
        h->resp = cat(h->resp, "\r\n", 2);
        if (h->status >= 200 || h->status == 101) break;
    }
    size_t vl;
    const char *v;
    h->chunked = h->until_close = 0;
    h->remaining = 0;
    if (ieq_n(h->verb, "HEAD", 5) || h->status == 204 || h->status == 304) { h->body_done = 1; return 0; }
    if ((v = find_resp_header(h, "Transfer-Encoding", 17, 0, &vl)) && vl >= 7 && ieq_n(v + vl - 7, "chunked", 7)) {
        h->chunked = 1;
        h->remaining = 0;
    } else if ((v = find_resp_header(h, "Content-Length", 14, 0, &vl))) {
        int ok;
        h->remaining = parse_u64(v, vl, 10, &ok);
        if (!h->remaining) h->body_done = 1;
    } else {
        h->until_close = 1;
    }
    return 0;
}

/* how many body bytes can be read without waiting the network for more;
 * waits for at least one when none is buffered. 0 = end of body. */
static DWORD body_available(handle *h, DWORD *err)
{
    *err = 0;
    for (;;) {
        if (h->body_done) return 0;
        if (h->chunked && !h->remaining) {      /* next chunk size line */
            char *line;
            size_t n;
            if (!read_line(h, &line, &n)) { *err = ERROR_WINHTTP_INVALID_SERVER_RESPONSE; return 0; }
            if (!n) continue;                   /* CRLF after the previous chunk */
            int ok;
            h->remaining = parse_u64(line, n, 16, &ok);
            if (!ok) { *err = ERROR_WINHTTP_INVALID_SERVER_RESPONSE; return 0; }
            if (!h->remaining) {                /* last chunk: trailers up to an empty line */
                while (read_line(h, &line, &n) && n) {}
                h->body_done = 1;
                return 0;
            }
        }
        DWORD buffered = h->p_len - h->p_pos;
        if (buffered) {
            if (h->until_close) return buffered;
            return h->remaining < buffered ? (DWORD)h->remaining : buffered;
        }
        int r = fill(h);
        if (r < 0) { *err = net_error(); return 0; }
        if (r == 0) {
            if (h->until_close) { h->body_done = 1; return 0; }
            *err = ERROR_WINHTTP_CONNECTION_ERROR;
            return 0;
        }
    }
}

static DWORD body_read(handle *h, BYTE *buf, DWORD len, DWORD *got)
{
    *got = 0;
    while (*got < len) {
        DWORD err, avail = body_available(h, &err);
        if (err) return *got ? 0 : err;
        if (!avail) break;
        DWORD k = len - *got < avail ? len - *got : avail;
        memcpy(buf + *got, h->pbuf + h->p_pos, k);
        h->p_pos += k;
        *got += k;
        if (!h->until_close) {
            h->remaining -= k;
            if (!h->remaining && !h->chunked) h->body_done = 1;
        }
        if (h->p_pos == h->p_len) break;    /* return what we have instead of waiting */
    }
    return 0;
}

static BOOL crack(LPCWSTR url, void *uc);           /* WinHttpCrackUrl, further down */

static int is_redirect(DWORD s) { return s == 301 || s == 302 || s == 303 || s == 307 || s == 308; }

/* Location: absolute or absolute-path; the request moves there */
static DWORD follow(handle *h)
{
    size_t vl;
    const char *v = find_resp_header(h, "Location", 8, 0, &vl);
    if (!v || !vl) return ERROR_WINHTTP_REDIRECT_FAILED;
    char *loc = dup_n(v, vl);
    if (loc[0] == '/') {
        heap_free(h->path);
        h->path = loc;
    } else {
        int n = MultiByteToWideChar(65001, 0, loc, -1, NULL, 0);
        WCHAR *w = heap_alloc((SIZE_T)n * sizeof(WCHAR));
        MultiByteToWideChar(65001, 0, loc, -1, w, n);
        heap_free(loc);
        WCHAR *host = NULL, *path = NULL;
        DWORD hl = 1, pl = 1, el = 1;
        struct { DWORD size; LPWSTR s; DWORD sl; int scheme; LPWSTR h; DWORD hl; WORD port; LPWSTR u; DWORD ul;
                 LPWSTR pw; DWORD pwl; LPWSTR p; DWORD pl; LPWSTR e; DWORD el; } uc;
        memset(&uc, 0, sizeof uc);
        uc.size = sizeof uc;
        uc.hl = hl; uc.pl = pl; uc.el = el;
        if (!crack(w, &uc)) { heap_free(w); return ERROR_WINHTTP_REDIRECT_FAILED; }
        host = wdup_n(uc.h, uc.hl);
        path = wdup_n(uc.p, uc.pl + uc.el);
        heap_free(h->host);
        h->host = host;
        h->port = uc.port;
        if (uc.scheme == INTERNET_SCHEME_HTTPS) h->flags |= WINHTTP_FLAG_SECURE; else h->flags &= ~WINHTTP_FLAG_SECURE;
        heap_free(h->path);
        h->path = path[0] ? wide_to_utf8(path, -1) : dup_n("/", 1);
        heap_free(path);
        heap_free(w);
    }
    if (h->status == 303 || ((h->status == 301 || h->status == 302) && ieq_n(h->verb, "POST", 5))) {
        heap_free(h->verb);
        h->verb = dup_n("GET", 3);
        h->body_len = h->total_len = 0;
        remove_header(&h->hdrs, "Content-Length", 14);
        remove_header(&h->hdrs, "Content-Type", 12);
    }
    return 0;
}

static DWORD do_receive(handle *h)
{
    for (int hops = 0;; hops++) {
        DWORD err = read_head(h);
        if (err) return err;
        if (!is_redirect(h->status) || h->no_redirect) return 0;
        if (hops >= 10) return ERROR_WINHTTP_REDIRECT_FAILED;
        if ((err = follow(h))) return err;
        if ((err = send_head(h))) return err;
    }
}

/* ---------------- async: one worker per operation ---------------- */

enum { OP_SEND, OP_RECEIVE, OP_AVAIL, OP_READ, OP_WRITE };
typedef struct { handle *h; int op; BYTE *buf; DWORD len; } work;
typedef struct { DWORD_PTR api; DWORD error; } ASYNC_RESULT;

static void fail_async(handle *h, DWORD api, DWORD err)
{
    ASYNC_RESULT r = { api, err };
    notify(h, WINHTTP_CALLBACK_STATUS_REQUEST_ERROR, &r, sizeof r);
}

static DWORD __stdcall worker(void *arg)
{
    work w = *(work *)arg;
    heap_free(arg);
    handle *h = w.h;
    DWORD err, n;
    switch (w.op) {
    case OP_SEND:
        if ((err = send_head(h))) fail_async(h, API_SEND_REQUEST, err);
        else notify(h, WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE, NULL, 0);
        break;
    case OP_WRITE:
        if (!write_bytes(h, w.buf, w.len)) fail_async(h, API_WRITE_DATA, net_error());
        else { n = w.len; h->written += n; notify(h, WINHTTP_CALLBACK_STATUS_WRITE_COMPLETE, &n, sizeof n); }
        break;
    case OP_RECEIVE:
        if ((err = do_receive(h))) fail_async(h, API_RECEIVE_RESPONSE, err);
        else notify(h, WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE, NULL, 0);
        break;
    case OP_AVAIL:
        n = body_available(h, &err);
        if (err) fail_async(h, API_QUERY_DATA_AVAILABLE, err);
        else notify(h, WINHTTP_CALLBACK_STATUS_DATA_AVAILABLE, &n, sizeof n);
        break;
    case OP_READ:
        if ((err = body_read(h, w.buf, w.len, &n))) fail_async(h, API_READ_DATA, err);
        else notify(h, WINHTTP_CALLBACK_STATUS_READ_COMPLETE, w.buf, n);
        break;
    }
    release(h);
    return 0;
}

static BOOL start_async(handle *h, int op, void *buf, DWORD len)
{
    work *w = heap_alloc(sizeof *w);
    if (!w) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return FALSE; }
    w->h = h; w->op = op; w->buf = buf; w->len = len;
    __atomic_add_fetch(&h->refs, 1, __ATOMIC_SEQ_CST);
    HANDLE t = CreateThread(NULL, 0, worker, w, 0, NULL);
    if (!t) { heap_free(w); release(h); SetLastError(ERROR_NOT_ENOUGH_MEMORY); return FALSE; }
    CloseHandle(t);
    return TRUE;
}

/* ---------------- the request calls ---------------- */

EXPORT BOOL WinHttpSendRequest(void *req, LPCWSTR headers, DWORD hlen, LPVOID data, DWORD dlen, DWORD total, DWORD_PTR ctx)
{
    handle *h = check(req, H_REQUEST);
    if (!h) return FALSE;
    if (headers && !add_headers(h, headers, hlen, WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE)) return FALSE;
    if (ctx) h->ctx = ctx;
    heap_free(h->body);
    h->body = NULL;
    h->body_len = 0;
    if (data && dlen) {
        h->body = heap_alloc(dlen);
        if (!h->body) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return FALSE; }
        memcpy(h->body, data, dlen);
        h->body_len = dlen;
    }
    h->total_len = total;
    if (is_async(h)) return start_async(h, OP_SEND, NULL, 0);
    DWORD err = send_head(h);
    if (err) { SetLastError(err); return FALSE; }
    return TRUE;
}

EXPORT BOOL WinHttpWriteData(void *req, LPCVOID buf, DWORD len, DWORD *written)
{
    handle *h = check(req, H_REQUEST);
    if (written) *written = 0;
    if (!h) return FALSE;
    if (h->sock == INVALID_SOCKET || h->resp) { SetLastError(ERROR_WINHTTP_INCORRECT_HANDLE_STATE); return FALSE; }
    if (is_async(h)) return start_async(h, OP_WRITE, (void *)buf, len);
    if (!write_bytes(h, buf, len)) { SetLastError(net_error()); return FALSE; }
    h->written += len;
    if (written) *written = len;
    return TRUE;
}

EXPORT BOOL WinHttpReceiveResponse(void *req, LPVOID reserved)
{
    (void)reserved;
    handle *h = check(req, H_REQUEST);
    if (!h) return FALSE;
    if (h->sock == INVALID_SOCKET) { SetLastError(ERROR_WINHTTP_INCORRECT_HANDLE_STATE); return FALSE; }
    if (is_async(h)) return start_async(h, OP_RECEIVE, NULL, 0);
    DWORD err = do_receive(h);
    if (err) { SetLastError(err); return FALSE; }
    return TRUE;
}

EXPORT BOOL WinHttpQueryDataAvailable(void *req, DWORD *avail)
{
    handle *h = check(req, H_REQUEST);
    if (avail) *avail = 0;
    if (!h) return FALSE;
    if (!h->resp) { SetLastError(ERROR_WINHTTP_INCORRECT_HANDLE_STATE); return FALSE; }
    if (is_async(h)) return start_async(h, OP_AVAIL, NULL, 0);
    DWORD err, n = body_available(h, &err);
    if (err) { SetLastError(err); return FALSE; }
    if (avail) *avail = n;
    return TRUE;
}

EXPORT BOOL WinHttpReadData(void *req, LPVOID buf, DWORD len, DWORD *read)
{
    handle *h = check(req, H_REQUEST);
    if (read) *read = 0;
    if (!h) return FALSE;
    if (!h->resp) { SetLastError(ERROR_WINHTTP_INCORRECT_HANDLE_STATE); return FALSE; }
    if (is_async(h)) return start_async(h, OP_READ, buf, len);
    DWORD n, err = body_read(h, buf, len, &n);
    if (err) { SetLastError(err); return FALSE; }
    if (read) *read = n;
    return TRUE;
}

/* ---------------- response headers ---------------- */

static BOOL put_string(const char *s, size_t n, LPVOID buf, DWORD *len, int count_nul)
{
    int need = n ? MultiByteToWideChar(65001, 0, s, (int)n, NULL, 0) : 0;
    DWORD bytes = (DWORD)(need + 1) * sizeof(WCHAR);
    if (!buf || *len < bytes) { *len = bytes; SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
    if (need) MultiByteToWideChar(65001, 0, s, (int)n, buf, need);
    ((WCHAR *)buf)[need] = 0;
    *len = (DWORD)(need + count_nul) * sizeof(WCHAR);
    return TRUE;
}

static const struct { DWORD level; const char *name; } known[] = {
    { 1, "Content-Type" }, { 5, "Content-Length" }, { 33, "Location" }, { 29, "Content-Encoding" },
    { 9, "Date" }, { 37, "Server" }, { 46, "Set-Cookie" }, { 47, "Cookie" }, { 39, "Accept-Ranges" },
    { 44, "Cache-Control" }, { 2, "Content-Transfer-Encoding" }, { 6, "Content-Language" },
    { 10, "Expires" }, { 11, "Last-Modified" }, { 35, "Connection" }, { 63, "Transfer-Encoding" },
    { 40, "WWW-Authenticate" }, { 41, "Proxy-Authenticate" }, { 54, "ETag" }, { 49, "Accept-Encoding" },
};

EXPORT BOOL WinHttpQueryHeaders(void *req, DWORD level, LPCWSTR name, LPVOID buf, DWORD *len, DWORD *index)
{
    handle *h = check(req, H_REQUEST);
    if (!h) return FALSE;
    if (!len) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    DWORD info = level & 0xFFFF, mods = level & 0xFFFF0000;
    if (mods & WINHTTP_QUERY_FLAG_REQUEST_HEADERS) {
        if (info != WINHTTP_QUERY_RAW_HEADERS_CRLF) { SetLastError(ERROR_WINHTTP_HEADER_NOT_FOUND); return FALSE; }
        return put_string(h->hdrs ? h->hdrs : "", h->hdrs ? strlen(h->hdrs) : 0, buf, len, 0);
    }
    if (!h->resp) { SetLastError(ERROR_WINHTTP_INCORRECT_HANDLE_STATE); return FALSE; }
    const char *v = NULL;
    size_t vl = 0;
    char tmp[16];
    const char *status_end = h->resp;
    while (*status_end && *status_end != '\r') status_end++;
    switch (info) {
    case WINHTTP_QUERY_STATUS_CODE:
        utoa10(h->status, tmp);
        v = tmp; vl = strlen(tmp);
        break;
    case WINHTTP_QUERY_VERSION:
        v = h->resp; vl = 8;
        break;
    case WINHTTP_QUERY_STATUS_TEXT: {
        const char *s = h->resp;
        int sp = 0;
        while (s < status_end && sp < 2) if (*s++ == ' ') sp++;
        v = s; vl = (size_t)(status_end - s);
        break;
    }
    case WINHTTP_QUERY_RAW_HEADERS_CRLF:
        return put_string(h->resp, strlen(h->resp), buf, len, 0);
    case WINHTTP_QUERY_RAW_HEADERS: {          /* NUL-separated, double NUL at the end */
        size_t n = strlen(h->resp);
        char *raw = dup_n(h->resp, n);
        size_t o = 0;
        for (size_t i = 0; i < n; i++) {
            if (h->resp[i] == '\r') continue;
            raw[o++] = h->resp[i] == '\n' ? 0 : h->resp[i];
        }
        BOOL r = put_string(raw, o, buf, len, 0);
        heap_free(raw);
        return r;
    }
    case WINHTTP_QUERY_CUSTOM: {
        if (!name) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
        char *n8 = wide_to_utf8(name, -1);
        v = find_resp_header(h, n8, strlen(n8), index ? *index : 0, &vl);
        heap_free(n8);
        break;
    }
    default:
        for (size_t i = 0; i < sizeof known / sizeof known[0]; i++)
            if (known[i].level == info) { v = find_resp_header(h, known[i].name, strlen(known[i].name), index ? *index : 0, &vl); break; }
        break;
    }
    if (!v) { SetLastError(ERROR_WINHTTP_HEADER_NOT_FOUND); return FALSE; }
    if (index && info != WINHTTP_QUERY_STATUS_CODE && info != WINHTTP_QUERY_STATUS_TEXT && info != WINHTTP_QUERY_VERSION) (*index)++;
    if (mods & WINHTTP_QUERY_FLAG_NUMBER) {
        if (!buf || *len < 4) { *len = 4; SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
        int ok;
        *(DWORD *)buf = (DWORD)parse_u64(v, vl, 10, &ok);
        *len = 4;
        return TRUE;
    }
    return put_string(v, vl, buf, len, 0);
}

/* ---------------- proxy configuration: always direct ---------------- */

typedef struct { BOOL fAutoDetect; LPWSTR lpszAutoConfigUrl, lpszProxy, lpszProxyBypass; } IE_PROXY_CONFIG;
typedef struct { DWORD dwAccessType; LPWSTR lpszProxy, lpszProxyBypass; } PROXY_INFO;

EXPORT BOOL WinHttpGetIEProxyConfigForCurrentUser(IE_PROXY_CONFIG *cfg)
{
    if (!cfg) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    memset(cfg, 0, sizeof *cfg);
    return TRUE;
}

EXPORT BOOL WinHttpGetDefaultProxyConfiguration(PROXY_INFO *info)
{
    if (!info) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    memset(info, 0, sizeof *info);
    info->dwAccessType = 1;                 /* WINHTTP_ACCESS_TYPE_NO_PROXY */
    return TRUE;
}

EXPORT BOOL WinHttpGetProxyForUrl(void *session, LPCWSTR url, void *options, PROXY_INFO *info)
{
    (void)url; (void)options;
    if (!check(session, H_SESSION)) return FALSE;
    if (info) memset(info, 0, sizeof *info);
    SetLastError(ERROR_WINHTTP_AUTODETECTION_FAILED);
    return FALSE;
}

EXPORT BOOL WinHttpDetectAutoProxyConfigUrl(DWORD flags, LPWSTR *url)
{
    (void)flags;
    if (url) *url = NULL;
    SetLastError(ERROR_WINHTTP_AUTODETECTION_FAILED);
    return FALSE;
}

EXPORT BOOL WinHttpCheckPlatform(void) { return TRUE; }

/* ---------------- WinHttpCrackUrl ---------------- */

typedef struct {
    DWORD  dwStructSize;
    LPWSTR lpszScheme;    DWORD dwSchemeLength;
    int    nScheme;
    LPWSTR lpszHostName;  DWORD dwHostNameLength;
    WORD   nPort;
    LPWSTR lpszUserName;  DWORD dwUserNameLength;
    LPWSTR lpszPassword;  DWORD dwPasswordLength;
    LPWSTR lpszUrlPath;   DWORD dwUrlPathLength;
    LPWSTR lpszExtraInfo; DWORD dwExtraInfoLength;
} URL_COMPONENTS;

/* a component: point into the URL when the caller gave a length but no
 * buffer, copy when it gave both; *len is the length in characters */
static BOOL put_part(LPWSTR *ptr, DWORD *len, const WCHAR *s, DWORD n)
{
    if (!*len) return TRUE;                              /* not wanted */
    if (!*ptr) { *ptr = (LPWSTR)s; *len = n; return TRUE; }
    if (*len <= n) { *len = n + 1; SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
    memcpy(*ptr, s, n * sizeof(WCHAR));
    (*ptr)[n] = 0;
    *len = n;
    return TRUE;
}

EXPORT BOOL WinHttpCrackUrl(LPCWSTR url, DWORD url_len, DWORD flags, URL_COMPONENTS *uc)
{
    (void)flags;
    if (!url || !uc || uc->dwStructSize != sizeof *uc) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    const WCHAR *end = url + (url_len ? url_len : wcslen(url));
    const WCHAR *p = url;
    while (p < end && *p != ':') p++;
    if (p + 2 >= end || p[1] != '/' || p[2] != '/') { SetLastError(ERROR_WINHTTP_UNRECOGNIZED_SCHEME); return FALSE; }
    DWORD slen = (DWORD)(p - url);
    int scheme;
    if (slen == 4 && lower(url[0]) == 'h' && lower(url[1]) == 't' && lower(url[2]) == 't' && lower(url[3]) == 'p') scheme = INTERNET_SCHEME_HTTP;
    else if (slen == 5 && lower(url[0]) == 'h' && lower(url[1]) == 't' && lower(url[2]) == 't' && lower(url[3]) == 'p' && lower(url[4]) == 's') scheme = INTERNET_SCHEME_HTTPS;
    else { SetLastError(ERROR_WINHTTP_UNRECOGNIZED_SCHEME); return FALSE; }
    const WCHAR *auth = p + 3, *aend = auth;
    while (aend < end && *aend != '/' && *aend != '?' && *aend != '#') aend++;
    /* user:password@ */
    const WCHAR *at = NULL;
    for (const WCHAR *q = auth; q < aend; q++) if (*q == '@') at = q;
    const WCHAR *user = auth, *uend = auth, *pass = auth, *pend = auth;
    const WCHAR *host = auth;
    if (at) {
        uend = user;
        while (uend < at && *uend != ':') uend++;
        if (uend < at) { pass = uend + 1; pend = at; } else { pass = pend = at; }
        host = at + 1;
    }
    const WCHAR *hend = host, *colon = NULL;
    if (hend < aend && *hend == '[') { while (hend < aend && *hend != ']') hend++; if (hend < aend) hend++; }
    else while (hend < aend && *hend != ':') hend++;
    if (hend < aend && *hend == ':') colon = hend;
    WORD port = scheme == INTERNET_SCHEME_HTTPS ? 443 : 80;
    if (colon) {
        DWORD v = 0;
        for (const WCHAR *q = colon + 1; q < aend; q++) {
            if (*q < '0' || *q > '9') { SetLastError(ERROR_WINHTTP_INVALID_URL); return FALSE; }
            v = v * 10 + (DWORD)(*q - '0');
            if (v > 65535) { SetLastError(ERROR_WINHTTP_INVALID_URL); return FALSE; }
        }
        if (colon + 1 < aend) port = (WORD)v;
    }
    if (hend == host) { SetLastError(ERROR_WINHTTP_INVALID_URL); return FALSE; }
    const WCHAR *path = aend, *pathend = aend;
    while (pathend < end && *pathend != '?' && *pathend != '#') pathend++;
    const WCHAR *extra = pathend;
    uc->nScheme = scheme;
    uc->nPort = port;
    return put_part(&uc->lpszScheme, &uc->dwSchemeLength, url, slen)
        && put_part(&uc->lpszHostName, &uc->dwHostNameLength, host, (DWORD)(hend - host))
        && put_part(&uc->lpszUserName, &uc->dwUserNameLength, user, (DWORD)(uend - user))
        && put_part(&uc->lpszPassword, &uc->dwPasswordLength, pass, (DWORD)(pend - pass))
        && put_part(&uc->lpszUrlPath, &uc->dwUrlPathLength, path, (DWORD)(pathend - path))
        && put_part(&uc->lpszExtraInfo, &uc->dwExtraInfoLength, extra, (DWORD)(end - extra));
}

static BOOL crack(LPCWSTR url, void *uc) { return WinHttpCrackUrl(url, 0, 0, uc); }
