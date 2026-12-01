/* winhttp.c - WinHTTP, handles and URL parsing only (phase 9a).
 *
 * Roblox's crash handler links WinHTTP to upload reports. Sessions,
 * connections and requests are real handles and WinHttpCrackUrl parses
 * like Windows, but sending fails with ERROR_WINHTTP_CANNOT_CONNECT:
 * there is no HTTP stack here yet (it comes with the Chromium phases).
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "wb/minidll.h"

#define ERROR_INVALID_HANDLE                 6
#define ERROR_WINHTTP_INVALID_URL            12005
#define ERROR_WINHTTP_UNRECOGNIZED_SCHEME    12006
#define ERROR_WINHTTP_INCORRECT_HANDLE_TYPE  12018
#define ERROR_WINHTTP_INCORRECT_HANDLE_STATE 12019
#define ERROR_WINHTTP_CANNOT_CONNECT         12029
#define ERROR_WINHTTP_HEADER_NOT_FOUND       12150

#define INTERNET_SCHEME_HTTP  1
#define INTERNET_SCHEME_HTTPS 2

enum { H_SESSION = 0x57485331, H_CONNECT, H_REQUEST };

typedef struct {
    DWORD  magic;
    WCHAR *host;
    WORD   port;
} handle;

static handle *new_handle(DWORD kind)
{
    handle *h = heap_zalloc(sizeof *h);
    if (h) h->magic = kind;
    else SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return h;
}

static handle *check(void *p, DWORD kind)
{
    handle *h = p;
    if (!h) { SetLastError(ERROR_INVALID_HANDLE); return NULL; }
    if (kind && h->magic != kind) { SetLastError(ERROR_WINHTTP_INCORRECT_HANDLE_TYPE); return NULL; }
    return h;
}

EXPORT void *WinHttpOpen(LPCWSTR agent, DWORD access, LPCWSTR proxy, LPCWSTR bypass, DWORD flags)
{
    (void)agent; (void)access; (void)proxy; (void)bypass; (void)flags;
    return new_handle(H_SESSION);
}

EXPORT void *WinHttpConnect(void *session, LPCWSTR server, WORD port, DWORD reserved)
{
    (void)reserved;
    if (!check(session, H_SESSION)) return NULL;
    if (!server || !server[0]) { SetLastError(ERROR_WINHTTP_INVALID_URL); return NULL; }
    handle *h = new_handle(H_CONNECT);
    if (!h) return NULL;
    size_t n = (wcslen(server) + 1) * sizeof(WCHAR);
    h->host = heap_alloc(n);
    if (h->host) memcpy(h->host, server, n);
    h->port = port;
    return h;
}

EXPORT void *WinHttpOpenRequest(void *connect, LPCWSTR verb, LPCWSTR object, LPCWSTR version,
                                LPCWSTR referrer, LPCWSTR *types, DWORD flags)
{
    (void)verb; (void)object; (void)version; (void)referrer; (void)types; (void)flags;
    if (!check(connect, H_CONNECT)) return NULL;
    return new_handle(H_REQUEST);
}

EXPORT BOOL WinHttpCloseHandle(void *p)
{
    handle *h = check(p, 0);
    if (!h) return FALSE;
    if (h->magic < H_SESSION || h->magic > H_REQUEST) { SetLastError(ERROR_INVALID_HANDLE); return FALSE; }
    h->magic = 0;
    heap_free(h->host);
    heap_free(h);
    return TRUE;
}

EXPORT BOOL WinHttpSetOption(void *p, DWORD option, LPVOID buf, DWORD len)
{
    (void)option; (void)buf; (void)len;
    return p ? TRUE : (SetLastError(ERROR_INVALID_HANDLE), FALSE);
}

EXPORT BOOL WinHttpSetTimeouts(void *p, int resolve, int connect, int send, int receive)
{
    if (!check(p, 0)) return FALSE;
    if (resolve < -1 || connect < -1 || send < -1 || receive < -1) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    return TRUE;
}

EXPORT BOOL WinHttpAddRequestHeaders(void *req, LPCWSTR headers, DWORD len, DWORD flags)
{
    (void)headers; (void)len; (void)flags;
    return check(req, H_REQUEST) != NULL;
}

EXPORT BOOL WinHttpSendRequest(void *req, LPCWSTR headers, DWORD hlen, LPVOID data, DWORD dlen, DWORD total, DWORD_PTR ctx)
{
    (void)headers; (void)hlen; (void)data; (void)dlen; (void)total; (void)ctx;
    if (!check(req, H_REQUEST)) return FALSE;
    SetLastError(ERROR_WINHTTP_CANNOT_CONNECT);
    return FALSE;
}

EXPORT BOOL WinHttpWriteData(void *req, LPCVOID buf, DWORD len, DWORD *written)
{
    (void)buf; (void)len;
    if (written) *written = 0;
    if (!check(req, H_REQUEST)) return FALSE;
    SetLastError(ERROR_WINHTTP_INCORRECT_HANDLE_STATE);
    return FALSE;
}

EXPORT BOOL WinHttpReceiveResponse(void *req, LPVOID reserved)
{
    (void)reserved;
    if (!check(req, H_REQUEST)) return FALSE;
    SetLastError(ERROR_WINHTTP_INCORRECT_HANDLE_STATE);
    return FALSE;
}

EXPORT BOOL WinHttpQueryHeaders(void *req, DWORD level, LPCWSTR name, LPVOID buf, DWORD *len, DWORD *index)
{
    (void)level; (void)name; (void)buf; (void)len; (void)index;
    if (!check(req, H_REQUEST)) return FALSE;
    SetLastError(ERROR_WINHTTP_HEADER_NOT_FOUND);
    return FALSE;
}

EXPORT BOOL WinHttpQueryDataAvailable(void *req, DWORD *avail)
{
    if (avail) *avail = 0;
    if (!check(req, H_REQUEST)) return FALSE;
    SetLastError(ERROR_WINHTTP_INCORRECT_HANDLE_STATE);
    return FALSE;
}

EXPORT BOOL WinHttpReadData(void *req, LPVOID buf, DWORD len, DWORD *read)
{
    (void)buf; (void)len;
    if (read) *read = 0;
    if (!check(req, H_REQUEST)) return FALSE;
    SetLastError(ERROR_WINHTTP_INCORRECT_HANDLE_STATE);
    return FALSE;
}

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

static int lower(WCHAR c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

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
