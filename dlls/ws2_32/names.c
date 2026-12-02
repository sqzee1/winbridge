/* names.c - byte order, address text, name resolution (NtWbNetInfo runs
 * the host's getaddrinfo/getnameinfo), hostent/servent/protoent.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "ws2.h"

#define CP_UTF8 65001

size_t ws_strlcpy(char *d, const char *s, size_t cap)
{
    size_t n = strlen(s);
    if (cap) {
        size_t c = n < cap - 1 ? n : cap - 1;
        memcpy(d, s, c);
        d[c] = 0;
    }
    return n;
}

int ws_addr_len(const struct sockaddr *sa)
{
    if (!sa) return 0;
    return sa->sa_family == AF_INET ? 16 : sa->sa_family == AF_INET6 ? 28 : 0;
}

static char *w_to_utf8(const WCHAR *s)
{
    if (!s) return NULL;
    int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, NULL, 0, NULL, NULL);
    char *a = n > 0 ? heap_alloc((SIZE_T)n) : NULL;
    if (a) WideCharToMultiByte(CP_UTF8, 0, s, -1, a, n, NULL, NULL);
    return a;
}

/* ---- byte order ---- */

EXPORT ULONG  htonl(ULONG v)  { return __builtin_bswap32(v); }
EXPORT USHORT htons(USHORT v) { return __builtin_bswap16(v); }
EXPORT ULONG  ntohl(ULONG v)  { return __builtin_bswap32(v); }
EXPORT USHORT ntohs(USHORT v) { return __builtin_bswap16(v); }

EXPORT int WSAHtonl(SOCKET s, ULONG v, ULONG *out) { (void)s; if (!out) return ws_set(WSAEFAULT); *out = htonl(v); return 0; }
EXPORT int WSAHtons(SOCKET s, USHORT v, USHORT *out) { (void)s; if (!out) return ws_set(WSAEFAULT); *out = htons(v); return 0; }
EXPORT int WSANtohl(SOCKET s, ULONG v, ULONG *out) { (void)s; if (!out) return ws_set(WSAEFAULT); *out = ntohl(v); return 0; }
EXPORT int WSANtohs(SOCKET s, USHORT v, USHORT *out) { (void)s; if (!out) return ws_set(WSAEFAULT); *out = ntohs(v); return 0; }

/* ---- address text ---- */

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* strict dotted quad: four decimal parts 0..255 */
static int pton4(const char *s, BYTE *out, const char **end)
{
    for (int i = 0; i < 4; i++) {
        if (*s < '0' || *s > '9') return 0;
        unsigned v = 0;
        int digits = 0;
        while (*s >= '0' && *s <= '9') { v = v * 10 + (unsigned)(*s++ - '0'); if (++digits > 3) return 0; }
        if (v > 255) return 0;
        out[i] = (BYTE)v;
        if (i < 3) { if (*s != '.') return 0; s++; }
    }
    if (end) *end = s; else if (*s) return 0;
    return 1;
}

static int pton6(const char *s, BYTE *out, const char **end)
{
    USHORT g[8];
    int n = 0, gap = -1;
    memset(out, 0, 16);
    if (s[0] == ':') { if (s[1] != ':') return 0; s += 2; gap = 0; if (!*s || *s == '%' || *s == ']') goto done; }
    for (;;) {
        /* an IPv4 tail? */
        const char *p = s;
        while (hexval(*p) >= 0) p++;
        if (*p == '.') {
            if (n > 6) return 0;
            BYTE v4[4];
            if (!pton4(s, v4, &s)) return 0;
            g[n++] = (USHORT)(v4[0] << 8 | v4[1]);
            g[n++] = (USHORT)(v4[2] << 8 | v4[3]);
            break;
        }
        int digits = 0;
        unsigned v = 0;
        while (hexval(*s) >= 0) { v = v * 16 + (unsigned)hexval(*s++); if (++digits > 4) return 0; }
        if (!digits || n >= 8) return 0;
        g[n++] = (USHORT)v;
        if (*s != ':') break;
        s++;
        if (*s == ':') {
            if (gap >= 0) return 0;
            gap = n;
            s++;
            if (!*s || *s == '%' || *s == ']') break;
        }
    }
done:
    if (gap < 0 && n != 8) return 0;
    if (gap >= 0 && n > 7) return 0;
    {
        int tail = gap >= 0 ? n - gap : 0, head = gap >= 0 ? gap : n;
        for (int i = 0; i < head; i++) { out[i * 2] = (BYTE)(g[i] >> 8); out[i * 2 + 1] = (BYTE)g[i]; }
        for (int i = 0; i < tail; i++) {
            int k = 8 - tail + i;
            out[k * 2] = (BYTE)(g[head + i] >> 8);
            out[k * 2 + 1] = (BYTE)g[head + i];
        }
    }
    if (end) *end = s; else if (*s) return 0;
    return 1;
}

int ws_pton(int family, const char *s, void *out)
{
    if (family == AF_INET) return pton4(s, out, NULL);
    if (family == AF_INET6) return pton6(s, out, NULL);
    return -1;
}

static int put_dec(char *p, unsigned v)
{
    char t[12];
    int n = 0;
    do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    for (int i = 0; i < n; i++) p[i] = t[n - 1 - i];
    return n;
}

static int ntop4(const BYTE *a, char *p)
{
    int n = 0;
    for (int i = 0; i < 4; i++) {
        n += put_dec(p + n, a[i]);
        if (i < 3) p[n++] = '.';
    }
    p[n] = 0;
    return n;
}

static int ntop6(const BYTE *a, char *p)
{
    static const char hex[] = "0123456789abcdef";
    USHORT g[8];
    for (int i = 0; i < 8; i++) g[i] = (USHORT)(a[i * 2] << 8 | a[i * 2 + 1]);
    int n = 0;
    /* ::ffff:a.b.c.d and ::a.b.c.d (not :: or ::1) */
    if (!g[0] && !g[1] && !g[2] && !g[3] && !g[4] && (g[5] == 0xffff || (!g[5] && g[6]))) {
        memcpy(p, g[5] ? "::ffff:" : "::", g[5] ? 7 : 2);
        n = g[5] ? 7 : 2;
        return n + ntop4(a + 12, p + n);
    }
    int best = -1, best_len = 0;
    for (int i = 0; i < 8;) {
        if (g[i]) { i++; continue; }
        int j = i;
        while (j < 8 && !g[j]) j++;
        if (j - i > best_len) { best = i; best_len = j - i; }
        i = j;
    }
    if (best_len < 2) best = -1;
    for (int i = 0; i < 8; i++) {
        if (i == best) {
            p[n++] = ':';
            if (i == 0) p[n++] = ':';
            i += best_len - 1;
            continue;
        }
        int started = 0;
        for (int sh = 12; sh >= 0; sh -= 4) {
            int d = (g[i] >> sh) & 15;
            if (d || started || !sh) { p[n++] = hex[d]; started = 1; }
        }
        if (i < 7) p[n++] = ':';
    }
    p[n] = 0;
    return n;
}

int ws_ntop(int family, const void *addr, char *out, int cap)
{
    char t[64];
    int n = family == AF_INET ? ntop4(addr, t) : ntop6(addr, t);
    if (n + 1 > cap) return -1;
    memcpy(out, t, (size_t)n + 1);
    return n;
}

EXPORT const char *inet_ntop(int family, const void *addr, char *out, size_t cap)
{
    if (!addr || !out) { ws_set(WSAEFAULT); return NULL; }
    if (family != AF_INET && family != AF_INET6) { ws_set(WSAEAFNOSUPPORT); return NULL; }
    if (ws_ntop(family, addr, out, (int)cap) < 0) { ws_set(WSAEINVAL); return NULL; }
    return out;
}

EXPORT int inet_pton(int family, const char *s, void *out)
{
    if (!s || !out) return ws_set(WSAEFAULT);
    int r = ws_pton(family, s, out);
    if (r < 0) return ws_set(WSAEAFNOSUPPORT);
    return r;
}

EXPORT const WCHAR *InetNtopW(int family, const void *addr, WCHAR *out, size_t cap)
{
    char t[64];
    if (!out) { ws_set(WSAEFAULT); return NULL; }
    if (!inet_ntop(family, addr, t, sizeof t)) return NULL;
    size_t n = strlen(t);
    if (n + 1 > cap) { ws_set(WSAEINVAL); return NULL; }
    for (size_t i = 0; i <= n; i++) out[i] = (WCHAR)t[i];
    return out;
}

EXPORT int InetPtonW(int family, const WCHAR *s, void *out)
{
    char t[64];
    if (!s || !out) return ws_set(WSAEFAULT);
    size_t i = 0;
    for (; s[i] && i < sizeof t - 1; i++) { if (s[i] > 127) return 0; t[i] = (char)s[i]; }
    if (s[i]) return 0;
    t[i] = 0;
    return inet_pton(family, t, out);
}

/* inet_addr: the classic forms a, a.b, a.b.c, a.b.c.d in decimal, octal or hex */
EXPORT ULONG inet_addr(const char *s)
{
    if (!s) return 0xFFFFFFFF;
    ULONG parts[4];
    int n = 0;
    for (;;) {
        if (*s < '0' || *s > '9') return 0xFFFFFFFF;
        uint64_t v = 0;
        int base = 10;
        if (*s == '0') { base = 8; s++; if (*s == 'x' || *s == 'X') { base = 16; s++; } }
        while (hexval(*s) >= 0 && hexval(*s) < base) { v = v * (unsigned)base + (unsigned)hexval(*s++); if (v > 0xFFFFFFFF) return 0xFFFFFFFF; }
        parts[n++] = (ULONG)v;
        if (*s == '.' && n < 4) { s++; continue; }
        break;
    }
    if (*s && *s != ' ') return 0xFFFFFFFF;
    ULONG r;
    switch (n) {
    case 1: r = parts[0]; break;
    case 2: if (parts[0] > 255 || parts[1] > 0xFFFFFF) return 0xFFFFFFFF; r = parts[0] << 24 | parts[1]; break;
    case 3: if (parts[0] > 255 || parts[1] > 255 || parts[2] > 0xFFFF) return 0xFFFFFFFF;
            r = parts[0] << 24 | parts[1] << 16 | parts[2]; break;
    default:
        for (int i = 0; i < 4; i++) if (parts[i] > 255) return 0xFFFFFFFF;
        r = parts[0] << 24 | parts[1] << 16 | parts[2] << 8 | parts[3];
    }
    return htonl(r);
}

EXPORT char *inet_ntoa(ULONG addr)                      /* struct in_addr by value */
{
    static char buf[16];
    ntop4((const BYTE *)&addr, buf);
    return buf;
}

/* "1.2.3.4:80", "[::1%3]:80" (no port when 0) */
static int addr_to_text(const struct sockaddr *sa, DWORD len, char *t)
{
    int n;
    if (sa->sa_family == AF_INET && len >= 16) {
        const struct sockaddr_in *a = (const struct sockaddr_in *)sa;
        n = ntop4((const BYTE *)&a->sin_addr, t);
        if (a->sin_port) { t[n++] = ':'; n += put_dec(t + n, ntohs(a->sin_port)); t[n] = 0; }
        return n;
    }
    if (sa->sa_family == AF_INET6 && len >= 28) {
        const struct sockaddr_in6 *a = (const struct sockaddr_in6 *)sa;
        n = 0;
        if (a->sin6_port) t[n++] = '[';
        n += ntop6(a->sin6_addr, t + n);
        if (a->sin6_scope_id) { t[n++] = '%'; n += put_dec(t + n, a->sin6_scope_id); }
        if (a->sin6_port) { t[n++] = ']'; t[n++] = ':'; n += put_dec(t + n, ntohs(a->sin6_port)); }
        t[n] = 0;
        return n;
    }
    return -1;
}

EXPORT int WSAAddressToStringA(struct sockaddr *sa, DWORD len, WSAPROTOCOL_INFOA *info, char *out, DWORD *out_len)
{
    (void)info;
    char t[80];
    if (!sa || !out_len) return ws_set(WSAEFAULT);
    int n = addr_to_text(sa, len, t);
    if (n < 0) return ws_set(WSAEINVAL);
    if (!out || *out_len < (DWORD)n + 1) { *out_len = (DWORD)n + 1; return ws_set(WSAEFAULT); }
    memcpy(out, t, (size_t)n + 1);
    *out_len = (DWORD)n + 1;
    return 0;
}

EXPORT int WSAAddressToStringW(struct sockaddr *sa, DWORD len, WSAPROTOCOL_INFOW *info, WCHAR *out, DWORD *out_len)
{
    (void)info;
    char t[80];
    if (!sa || !out_len) return ws_set(WSAEFAULT);
    int n = addr_to_text(sa, len, t);
    if (n < 0) return ws_set(WSAEINVAL);
    if (!out || *out_len < (DWORD)n + 1) { *out_len = (DWORD)n + 1; return ws_set(WSAEFAULT); }
    for (int i = 0; i <= n; i++) out[i] = (WCHAR)t[i];
    *out_len = (DWORD)n + 1;
    return 0;
}

static int parse_port(const char *s, USHORT *port)
{
    unsigned v = 0;
    if (!*s) return 0;
    while (*s >= '0' && *s <= '9') { v = v * 10 + (unsigned)(*s++ - '0'); if (v > 65535) return 0; }
    if (*s) return 0;
    *port = htons((USHORT)v);
    return 1;
}

EXPORT int WSAStringToAddressA(char *str, int family, WSAPROTOCOL_INFOA *info, struct sockaddr *sa, int *len)
{
    (void)info;
    if (!str || !sa || !len) return ws_set(WSAEFAULT);
    if (family == AF_INET) {
        if (*len < 16) { *len = 16; return ws_set(WSAEFAULT); }
        struct sockaddr_in a;
        memset(&a, 0, sizeof a);
        a.sin_family = AF_INET;
        const char *end;
        if (!pton4(str, (BYTE *)&a.sin_addr, &end)) return ws_set(WSAEINVAL);
        if (*end == ':') { if (!parse_port(end + 1, &a.sin_port)) return ws_set(WSAEINVAL); }
        else if (*end) return ws_set(WSAEINVAL);
        memcpy(sa, &a, 16);
        *len = 16;
        return 0;
    }
    if (family == AF_INET6) {
        if (*len < 28) { *len = 28; return ws_set(WSAEFAULT); }
        struct sockaddr_in6 a;
        memset(&a, 0, sizeof a);
        a.sin6_family = AF_INET6;
        const char *p = str, *end;
        int br = *p == '[';
        if (br) p++;
        if (!pton6(p, a.sin6_addr, &end)) return ws_set(WSAEINVAL);
        if (*end == '%') {
            unsigned v = 0;
            end++;
            while (*end >= '0' && *end <= '9') v = v * 10 + (unsigned)(*end++ - '0');
            a.sin6_scope_id = v;
        }
        if (br) {
            if (*end != ']') return ws_set(WSAEINVAL);
            end++;
            if (*end == ':') { if (!parse_port(end + 1, &a.sin6_port)) return ws_set(WSAEINVAL); }
            else if (*end) return ws_set(WSAEINVAL);
        } else if (*end) return ws_set(WSAEINVAL);
        memcpy(sa, &a, 28);
        *len = 28;
        return 0;
    }
    return ws_set(WSAEINVAL);
}

EXPORT int WSAStringToAddressW(WCHAR *str, int family, WSAPROTOCOL_INFOW *info, struct sockaddr *sa, int *len)
{
    (void)info;
    if (!str) return ws_set(WSAEFAULT);
    char t[128];
    size_t i = 0;
    for (; str[i] && i < sizeof t - 1; i++) { if (str[i] > 127) return ws_set(WSAEINVAL); t[i] = (char)str[i]; }
    t[i] = 0;
    return WSAStringToAddressA(t, family, NULL, sa, len);
}

/* ---- getaddrinfo ---- */

typedef struct addrinfo {
    int    ai_flags, ai_family, ai_socktype, ai_protocol;
    size_t ai_addrlen;
    char  *ai_canonname;
    struct sockaddr *ai_addr;
    struct addrinfo *ai_next;
} ADDRINFOA;

typedef struct addrinfoW {
    int    ai_flags, ai_family, ai_socktype, ai_protocol;
    size_t ai_addrlen;
    WCHAR *ai_canonname;
    struct sockaddr *ai_addr;
    struct addrinfoW *ai_next;
} ADDRINFOW;

typedef struct addrinfoexW {
    int    ai_flags, ai_family, ai_socktype, ai_protocol;
    size_t ai_addrlen;
    WCHAR *ai_canonname;
    struct sockaddr *ai_addr;
    void  *ai_blob;
    size_t ai_bloblen;
    GUID  *ai_provider;
    struct addrinfoexW *ai_next;
} ADDRINFOEXW;

#define AI_CANONNAME 0x2

/* the host's answer for node/service (UTF-8); returns 0 or a WSA error */
static int resolve(const char *node, const char *service, int flags, int family, int socktype, int protocol,
                   wb_net_gai_out **out)
{
    if (!node && !service) return WSAHOST_NOT_FOUND;
    ULONG nl = node ? (ULONG)strlen(node) : 0, sl = service ? (ULONG)strlen(service) : 0;
    ULONG in_len = (ULONG)sizeof(wb_net_gai_in) + nl + sl;
    wb_net_gai_in *in = heap_alloc(in_len);
    if (!in) return WSA_NOT_ENOUGH_MEMORY;
    in->flags = flags;
    in->family = family;
    in->socktype = socktype;
    in->protocol = protocol;
    in->node_len = nl;
    in->service_len = sl;
    if (nl) memcpy(in + 1, node, nl);
    if (sl) memcpy((char *)(in + 1) + nl, service, sl);
    ULONG cap = 4096, need = 0;
    for (int tries = 0; tries < 4; tries++) {
        void *buf = heap_alloc(cap);
        if (!buf) { heap_free(in); return WSA_NOT_ENOUGH_MEMORY; }
        NTSTATUS st = NtWbNetInfo(WB_NET_GETADDRINFO, in, in_len, buf, cap, &need);
        if (NT_SUCCESS(st)) { heap_free(in); *out = buf; return 0; }
        heap_free(buf);
        if (st != STATUS_BUFFER_TOO_SMALL) { heap_free(in); return ws_error(st); }
        cap = need;
    }
    heap_free(in);
    return WSANO_RECOVERY;
}

/* each node, its address and (first node) the canonical name share one block */
static ADDRINFOA *build_a(const wb_net_gai_out *r, int flags)
{
    ADDRINFOA *head = NULL, **tail = &head;
    const char *canon = r->canon_off ? (const char *)r + r->canon_off : NULL;
    for (ULONG i = 0; i < r->count; i++) {
        const wb_net_gai_entry *e = &r->e[i];
        size_t cl = (i == 0 && canon && (flags & AI_CANONNAME)) ? strlen(canon) + 1 : 0;
        ADDRINFOA *a = heap_zalloc(sizeof *a + 32 + cl);
        if (!a) break;
        a->ai_family = e->family;
        a->ai_socktype = e->socktype;
        a->ai_protocol = e->protocol;
        a->ai_addrlen = e->addr_len;
        a->ai_addr = (struct sockaddr *)(a + 1);
        memcpy(a->ai_addr, e->addr, e->addr_len);
        if (cl) { a->ai_canonname = (char *)(a + 1) + 32; memcpy(a->ai_canonname, canon, cl); }
        *tail = a;
        tail = &a->ai_next;
    }
    return head;
}

static ADDRINFOW *build_w(const wb_net_gai_out *r, int flags)
{
    ADDRINFOW *head = NULL, **tail = &head;
    const char *canon = r->canon_off ? (const char *)r + r->canon_off : NULL;
    for (ULONG i = 0; i < r->count; i++) {
        const wb_net_gai_entry *e = &r->e[i];
        int cl = (i == 0 && canon && (flags & AI_CANONNAME)) ? MultiByteToWideChar(CP_UTF8, 0, canon, -1, NULL, 0) : 0;
        ADDRINFOW *a = heap_zalloc(sizeof *a + 32 + (SIZE_T)cl * 2);
        if (!a) break;
        a->ai_family = e->family;
        a->ai_socktype = e->socktype;
        a->ai_protocol = e->protocol;
        a->ai_addrlen = e->addr_len;
        a->ai_addr = (struct sockaddr *)(a + 1);
        memcpy(a->ai_addr, e->addr, e->addr_len);
        if (cl > 0) {
            a->ai_canonname = (WCHAR *)((char *)(a + 1) + 32);
            MultiByteToWideChar(CP_UTF8, 0, canon, -1, a->ai_canonname, cl);
        }
        *tail = a;
        tail = &a->ai_next;
    }
    return head;
}

static ADDRINFOEXW *build_exw(const wb_net_gai_out *r, int flags)
{
    ADDRINFOEXW *head = NULL, **tail = &head;
    const char *canon = r->canon_off ? (const char *)r + r->canon_off : NULL;
    for (ULONG i = 0; i < r->count; i++) {
        const wb_net_gai_entry *e = &r->e[i];
        int cl = (i == 0 && canon && (flags & AI_CANONNAME)) ? MultiByteToWideChar(CP_UTF8, 0, canon, -1, NULL, 0) : 0;
        ADDRINFOEXW *a = heap_zalloc(sizeof *a + 32 + (SIZE_T)cl * 2);
        if (!a) break;
        a->ai_family = e->family;
        a->ai_socktype = e->socktype;
        a->ai_protocol = e->protocol;
        a->ai_addrlen = e->addr_len;
        a->ai_addr = (struct sockaddr *)(a + 1);
        memcpy(a->ai_addr, e->addr, e->addr_len);
        if (cl > 0) {
            a->ai_canonname = (WCHAR *)((char *)(a + 1) + 32);
            MultiByteToWideChar(CP_UTF8, 0, canon, -1, a->ai_canonname, cl);
        }
        *tail = a;
        tail = &a->ai_next;
    }
    return head;
}

EXPORT int getaddrinfo(const char *node, const char *service, const ADDRINFOA *hints, ADDRINFOA **res)
{
    if (!res) { SetLastError(WSAEFAULT); return WSAEFAULT; }
    *res = NULL;
    int flags = hints ? hints->ai_flags : 0;
    wb_net_gai_out *r;
    int e = resolve(node, service, flags, hints ? hints->ai_family : 0, hints ? hints->ai_socktype : 0,
                    hints ? hints->ai_protocol : 0, &r);
    if (!e) {
        *res = build_a(r, flags);
        heap_free(r);
        if (!*res) e = WSANO_DATA;
    }
    SetLastError((DWORD)e);
    return e;
}

EXPORT void freeaddrinfo(ADDRINFOA *a)
{
    while (a) { ADDRINFOA *n = a->ai_next; heap_free(a); a = n; }
}

EXPORT int GetAddrInfoW(const WCHAR *node, const WCHAR *service, const ADDRINFOW *hints, ADDRINFOW **res)
{
    if (!res) { SetLastError(WSAEFAULT); return WSAEFAULT; }
    *res = NULL;
    char *n8 = w_to_utf8(node), *s8 = w_to_utf8(service);
    int flags = hints ? hints->ai_flags : 0;
    wb_net_gai_out *r;
    int e = resolve(n8, s8, flags, hints ? hints->ai_family : 0, hints ? hints->ai_socktype : 0,
                    hints ? hints->ai_protocol : 0, &r);
    heap_free(n8);
    heap_free(s8);
    if (!e) {
        *res = build_w(r, flags);
        heap_free(r);
        if (!*res) e = WSANO_DATA;
    }
    SetLastError((DWORD)e);
    return e;
}

EXPORT void FreeAddrInfoW(ADDRINFOW *a)
{
    while (a) { ADDRINFOW *n = a->ai_next; heap_free(a); a = n; }
}

EXPORT void FreeAddrInfoExW(ADDRINFOEXW *a)
{
    while (a) { ADDRINFOEXW *n = a->ai_next; heap_free(a); a = n; }
}

/* GetAddrInfoExW: overlapped requests run on a thread of their own */
typedef void (__stdcall *LOOKUP_COMPLETION)(DWORD err, DWORD bytes, WSAOVERLAPPED *ov);

typedef struct gai_job {
    char *node, *service;
    int flags, family, socktype, protocol;
    ADDRINFOEXW **result;
    WSAOVERLAPPED *ov;
    LOOKUP_COMPLETION done;
    LONG cancelled;
    LONG refs;
} gai_job;

static void job_free(gai_job *j)
{
    if (__atomic_sub_fetch(&j->refs, 1, __ATOMIC_ACQ_REL)) return;
    heap_free(j->node);
    heap_free(j->service);
    heap_free(j);
}

static int run_lookup(gai_job *j, ADDRINFOEXW **out)
{
    wb_net_gai_out *r;
    int e = resolve(j->node, j->service, j->flags, j->family, j->socktype, j->protocol, &r);
    *out = NULL;
    if (!e) {
        *out = build_exw(r, j->flags);
        heap_free(r);
        if (!*out) e = WSANO_DATA;
    }
    return e;
}

static DWORD __stdcall lookup_thread(void *arg)
{
    gai_job *j = arg;
    ADDRINFOEXW *res;
    int e = run_lookup(j, &res);
    if (__atomic_load_n(&j->cancelled, __ATOMIC_ACQUIRE)) { FreeAddrInfoExW(res); res = NULL; e = WSA_E_CANCELLED; }
    *j->result = res;
    j->ov->InternalHigh = 0;
    __atomic_store_n(&j->ov->Internal, (ULONG_PTR)e, __ATOMIC_RELEASE);
    if (j->ov->hEvent) SetEvent(j->ov->hEvent);
    if (j->done) j->done((DWORD)e, 0, j->ov);
    job_free(j);
    return 0;
}

#define NS_ALL 0
#define NS_DNS 12

EXPORT int GetAddrInfoExW(const WCHAR *name, const WCHAR *service, DWORD ns, GUID *provider,
                          const ADDRINFOEXW *hints, ADDRINFOEXW **result, void *timeout,
                          WSAOVERLAPPED *ov, LOOKUP_COMPLETION done, HANDLE *handle)
{
    (void)provider; (void)timeout;
    if (!result) { SetLastError(WSAEFAULT); return WSAEFAULT; }
    *result = NULL;
    if (ns != NS_ALL && ns != NS_DNS) { SetLastError(WSAEINVAL); return WSAEINVAL; }
    if ((done || handle) && !ov) { SetLastError(WSAEINVAL); return WSAEINVAL; }
    gai_job *j = heap_zalloc(sizeof *j);
    if (!j) { SetLastError(WSA_NOT_ENOUGH_MEMORY); return WSA_NOT_ENOUGH_MEMORY; }
    j->node = w_to_utf8(name);
    j->service = w_to_utf8(service);
    j->flags = hints ? hints->ai_flags & ~0x8000 /* AI_EXTENDED */ : 0;
    j->family = hints ? hints->ai_family : 0;
    j->socktype = hints ? hints->ai_socktype : 0;
    j->protocol = hints ? hints->ai_protocol : 0;
    j->refs = 1;
    if (!ov) {
        int e = run_lookup(j, result);
        job_free(j);
        SetLastError((DWORD)e);
        return e;
    }
    j->result = result;
    j->ov = ov;
    j->done = done;
    ov->Internal = WSA_IO_PENDING;
    if (handle) { j->refs++; *handle = (HANDLE)j; }
    HANDLE t = CreateThread(NULL, 0, lookup_thread, j, 0, NULL);
    if (!t) {
        if (handle) { *handle = NULL; j->refs--; }
        job_free(j);
        SetLastError(WSA_NOT_ENOUGH_MEMORY);
        return WSA_NOT_ENOUGH_MEMORY;
    }
    CloseHandle(t);
    SetLastError(WSA_IO_PENDING);
    return WSA_IO_PENDING;
}

/* the handle keeps a reference on the job until the cancel (or never: a small leak per lookup) */
EXPORT int GetAddrInfoExCancel(HANDLE *handle)
{
    if (!handle || !*handle) return WSA_INVALID_HANDLE;
    gai_job *j = *handle;
    __atomic_store_n(&j->cancelled, 1, __ATOMIC_RELEASE);
    *handle = NULL;
    job_free(j);
    return 0;
}

EXPORT int GetAddrInfoExOverlappedResult(WSAOVERLAPPED *ov)
{
    if (!ov) return WSAEINVAL;
    return (int)__atomic_load_n(&ov->Internal, __ATOMIC_ACQUIRE);
}

/* ---- getnameinfo ---- */

EXPORT int getnameinfo(const struct sockaddr *sa, int salen, char *host, DWORD host_len, char *serv,
                       DWORD serv_len, int flags)
{
    if (!sa || salen < (int)sizeof(struct sockaddr_in) || salen > 28) { SetLastError(WSAEFAULT); return WSAEFAULT; }
    if (sa->sa_family != AF_INET && sa->sa_family != AF_INET6) { SetLastError(WSAEAFNOSUPPORT); return WSAEAFNOSUPPORT; }
    wb_net_gni_in in;
    memset(&in, 0, sizeof in);
    in.flags = flags;
    in.addr_len = (ULONG)salen;
    memcpy(in.addr, sa, (size_t)salen);
    wb_net_gni_out *out = heap_alloc(sizeof *out);
    if (!out) { SetLastError(WSA_NOT_ENOUGH_MEMORY); return WSA_NOT_ENOUGH_MEMORY; }
    ULONG got;
    NTSTATUS st = NtWbNetInfo(WB_NET_GETNAMEINFO, &in, sizeof in, out, sizeof *out, &got);
    int e = NT_SUCCESS(st) ? 0 : ws_error(st);
    if (!e && host && host_len) { if (ws_strlcpy(host, out->host, host_len) >= host_len) e = WSAEFAULT; }
    if (!e && serv && serv_len) { if (ws_strlcpy(serv, out->serv, serv_len) >= serv_len) e = WSAEFAULT; }
    heap_free(out);
    SetLastError((DWORD)e);
    return e;
}

EXPORT int GetNameInfoW(const struct sockaddr *sa, int salen, WCHAR *host, DWORD host_len, WCHAR *serv,
                        DWORD serv_len, int flags)
{
    char h[1025], s[32];
    int e = getnameinfo(sa, salen, host ? h : NULL, host ? sizeof h : 0, serv ? s : NULL, serv ? sizeof s : 0, flags);
    if (e) return e;
    if (host && host_len && !MultiByteToWideChar(CP_UTF8, 0, h, -1, host, (int)host_len)) e = WSAEFAULT;
    if (!e && serv && serv_len && !MultiByteToWideChar(CP_UTF8, 0, s, -1, serv, (int)serv_len)) e = WSAEFAULT;
    SetLastError((DWORD)e);
    return e;
}

/* ---- host name ---- */

EXPORT int gethostname(char *name, int len)
{
    char buf[64];
    DWORD n = sizeof buf;
    if (!name || len <= 0) return ws_set(WSAEFAULT);
    if (!GetComputerNameA(buf, &n)) { ws_strlcpy(buf, "localhost", sizeof buf); n = 9; }
    if ((int)n >= len) return ws_set(WSAEFAULT);
    memcpy(name, buf, n + 1);
    return 0;
}

EXPORT int GetHostNameW(WCHAR *name, int len)
{
    char buf[64];
    if (!name) return ws_set(WSAEFAULT);
    if (gethostname(buf, sizeof buf)) return SOCKET_ERROR;
    int n = (int)strlen(buf);
    if (n >= len) return ws_set(WSAEFAULT);
    for (int i = 0; i <= n; i++) name[i] = (WCHAR)(BYTE)buf[i];
    return 0;
}

/* ---- hostent / servent / protoent (one static copy, as on old Winsock: per thread there) ---- */

struct hostent { char *h_name; char **h_aliases; short h_addrtype, h_length; char **h_addr_list; };
struct servent { char *s_name; char **s_aliases; char *s_proto; short s_port; };
struct protoent { char *p_name; char **p_aliases; short p_proto; };

#define MAX_HOST_ADDRS 16
static struct {
    struct hostent h;
    char name[256];
    char *aliases[1];
    char *list[MAX_HOST_ADDRS + 1];
    BYTE addrs[MAX_HOST_ADDRS][16];
} hst;

static struct hostent *fill_hostent(const char *name, int family, int len, const BYTE (*addrs)[16], int n)
{
    memset(&hst, 0, sizeof hst);
    ws_strlcpy(hst.name, name, sizeof hst.name);
    hst.h.h_name = hst.name;
    hst.h.h_aliases = hst.aliases;
    hst.h.h_addrtype = (short)family;
    hst.h.h_length = (short)len;
    for (int i = 0; i < n && i < MAX_HOST_ADDRS; i++) {
        memcpy(hst.addrs[i], addrs[i], (size_t)len);
        hst.list[i] = (char *)hst.addrs[i];
    }
    hst.h.h_addr_list = hst.list;
    return &hst.h;
}

EXPORT struct hostent *gethostbyname(const char *name)
{
    char local[64];
    if (!name || !*name) {
        if (gethostname(local, sizeof local)) return NULL;
        name = local;
    }
    wb_net_gai_out *r;
    int e = resolve(name, NULL, AI_CANONNAME, AF_INET, SOCK_STREAM, 0, &r);
    if (e) { SetLastError((DWORD)e); return NULL; }
    BYTE addrs[MAX_HOST_ADDRS][16];
    int n = 0;
    for (ULONG i = 0; i < r->count && n < MAX_HOST_ADDRS; i++)
        memcpy(addrs[n++], r->e[i].addr + 4, 4);
    const char *canon = r->canon_off ? (const char *)r + r->canon_off : name;
    struct hostent *h = n ? fill_hostent(canon, AF_INET, 4, (const BYTE (*)[16])addrs, n) : NULL;
    heap_free(r);
    if (!h) SetLastError(WSANO_DATA);
    return h;
}

EXPORT struct hostent *gethostbyaddr(const char *addr, int len, int type)
{
    if (!addr) { ws_set(WSAEFAULT); return NULL; }
    BYTE sa[28];
    memset(sa, 0, sizeof sa);
    int salen;
    if (type == AF_INET && len == 4) { struct sockaddr_in *a = (struct sockaddr_in *)sa; a->sin_family = AF_INET; memcpy(&a->sin_addr, addr, 4); salen = 16; }
    else if (type == AF_INET6 && len == 16) { struct sockaddr_in6 *a = (struct sockaddr_in6 *)sa; a->sin6_family = AF_INET6; memcpy(a->sin6_addr, addr, 16); salen = 28; }
    else { ws_set(WSAEFAULT); return NULL; }
    char host[1025];
    int e = getnameinfo((struct sockaddr *)sa, salen, host, sizeof host, NULL, 0, 0x04 /* NI_NAMEREQD */);
    if (e) { SetLastError(e == WSAEAFNOSUPPORT ? (DWORD)e : WSAHOST_NOT_FOUND); return NULL; }
    BYTE a[1][16];
    memcpy(a[0], addr, (size_t)len);
    return fill_hostent(host, type, len, (const BYTE (*)[16])a, 1);
}

static const struct { const char *name; USHORT port; const char *proto; } services[] = {
    { "echo", 7, "tcp" }, { "echo", 7, "udp" }, { "discard", 9, "tcp" }, { "daytime", 13, "tcp" },
    { "ftp-data", 20, "tcp" }, { "ftp", 21, "tcp" }, { "ssh", 22, "tcp" }, { "telnet", 23, "tcp" },
    { "smtp", 25, "tcp" }, { "time", 37, "tcp" }, { "domain", 53, "tcp" }, { "domain", 53, "udp" },
    { "bootps", 67, "udp" }, { "bootpc", 68, "udp" }, { "tftp", 69, "udp" }, { "gopher", 70, "tcp" },
    { "finger", 79, "tcp" }, { "http", 80, "tcp" }, { "pop3", 110, "tcp" }, { "nntp", 119, "tcp" },
    { "ntp", 123, "udp" }, { "imap", 143, "tcp" }, { "snmp", 161, "udp" }, { "ldap", 389, "tcp" },
    { "https", 443, "tcp" }, { "https", 443, "udp" }, { "smtps", 465, "tcp" }, { "submission", 587, "tcp" },
    { "ldaps", 636, "tcp" }, { "imaps", 993, "tcp" }, { "pop3s", 995, "tcp" },
};

static int str_ieq(const char *a, const char *b)
{
    for (; *a && *b; a++, b++) {
        char x = *a >= 'A' && *a <= 'Z' ? *a + 32 : *a, y = *b >= 'A' && *b <= 'Z' ? *b + 32 : *b;
        if (x != y) return 0;
    }
    return *a == *b;
}

static struct { struct servent s; char *aliases[1]; char name[32]; char proto[8]; } svt;

static struct servent *fill_servent(int i)
{
    memset(&svt, 0, sizeof svt);
    ws_strlcpy(svt.name, services[i].name, sizeof svt.name);
    ws_strlcpy(svt.proto, services[i].proto, sizeof svt.proto);
    svt.s.s_name = svt.name;
    svt.s.s_aliases = svt.aliases;
    svt.s.s_proto = svt.proto;
    svt.s.s_port = (short)htons(services[i].port);
    return &svt.s;
}

EXPORT struct servent *getservbyname(const char *name, const char *proto)
{
    if (!name) { ws_set(WSAEFAULT); return NULL; }
    for (int i = 0; i < (int)(sizeof services / sizeof *services); i++)
        if (str_ieq(services[i].name, name) && (!proto || str_ieq(services[i].proto, proto))) return fill_servent(i);
    SetLastError(WSANO_DATA);
    return NULL;
}

EXPORT struct servent *getservbyport(int port, const char *proto)
{
    USHORT p = ntohs((USHORT)port);
    for (int i = 0; i < (int)(sizeof services / sizeof *services); i++)
        if (services[i].port == p && (!proto || str_ieq(services[i].proto, proto))) return fill_servent(i);
    SetLastError(WSANO_DATA);
    return NULL;
}

static const struct { const char *name; short num; } protocols[] = {
    { "ip", 0 }, { "icmp", 1 }, { "ggp", 3 }, { "tcp", 6 }, { "pup", 12 }, { "udp", 17 }, { "idp", 22 },
    { "ipv6", 41 }, { "icmpv6", 58 }, { "nd", 77 }, { "raw", 255 },
};
static struct { struct protoent p; char *aliases[1]; char name[16]; } prt;

static struct protoent *fill_protoent(int i)
{
    memset(&prt, 0, sizeof prt);
    ws_strlcpy(prt.name, protocols[i].name, sizeof prt.name);
    prt.p.p_name = prt.name;
    prt.p.p_aliases = prt.aliases;
    prt.p.p_proto = protocols[i].num;
    return &prt.p;
}

EXPORT struct protoent *getprotobyname(const char *name)
{
    if (!name) { ws_set(WSAEFAULT); return NULL; }
    for (int i = 0; i < (int)(sizeof protocols / sizeof *protocols); i++)
        if (str_ieq(protocols[i].name, name)) return fill_protoent(i);
    SetLastError(WSANO_DATA);
    return NULL;
}

EXPORT struct protoent *getprotobynumber(int num)
{
    for (int i = 0; i < (int)(sizeof protocols / sizeof *protocols); i++)
        if (protocols[i].num == num) return fill_protoent(i);
    SetLastError(WSANO_DATA);
    return NULL;
}

/* ---- name service registration and lookup (WSALookupService*): no
 * namespace provider is installed, as on a Windows box with none ---- */

#define WSASERVICE_NOT_FOUND 10108
#define WSA_E_NO_MORE        10110

int WSALookupServiceBeginW(void *restrictions, DWORD flags, HANDLE *lookup)
{
    (void)restrictions; (void)flags;
    if (lookup) *lookup = NULL;
    return ws_set(WSASERVICE_NOT_FOUND);
}

int WSALookupServiceNextW(HANDLE lookup, DWORD flags, DWORD *len, void *results)
{
    (void)lookup; (void)flags; (void)len; (void)results;
    return ws_set(WSA_E_NO_MORE);
}

int WSALookupServiceEnd(HANDLE lookup) { (void)lookup; return 0; }

int WSASetServiceW(void *info, int op, DWORD flags)
{
    (void)info; (void)op; (void)flags;
    return ws_set(WSASERVICE_NOT_FOUND);
}
