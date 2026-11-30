/* netinfo.c - NtWbNetInfo: what ws2_32, iphlpapi and dnsapi ask the host
 * about the network. Name resolution is the host's (glibc getaddrinfo, so
 * /etc/hosts, nsswitch and systemd-resolved apply); interfaces come from
 * getifaddrs and /sys/class/net; DNS servers from /etc/resolv.conf.
 * Everything leaves in the Windows layout (AF_INET6 = 23, Windows AI_ and
 * NI_ flags).
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define _GNU_SOURCE
#include "wbcore.h"
#include "wb/afd.h"

#include <arpa/inet.h>
#include <errno.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define W_AF_INET  2
#define W_AF_INET6 23

#define WSAEINVAL          10022
#define WSAESOCKTNOSUPPORT 10044
#define WSAEAFNOSUPPORT    10047
#define WSATYPE_NOT_FOUND  10109
#define WSAHOST_NOT_FOUND  11001
#define WSATRY_AGAIN       11002
#define WSANO_RECOVERY     11003
#define WSANO_DATA         11004
#define WSA_NOT_ENOUGH_MEMORY 8

static int fam_to_linux(int f) { return f == W_AF_INET ? AF_INET : f == W_AF_INET6 ? AF_INET6 : f == 0 ? AF_UNSPEC : -1; }

static ULONG addr_to_win(const struct sockaddr *a, uint8_t *w)
{
    if (a->sa_family == AF_INET) {
        memcpy(w, a, sizeof(struct sockaddr_in));
        *(uint16_t *)w = W_AF_INET;
        return sizeof(struct sockaddr_in);
    }
    if (a->sa_family == AF_INET6) {
        memcpy(w, a, sizeof(struct sockaddr_in6));
        *(uint16_t *)w = W_AF_INET6;
        return sizeof(struct sockaddr_in6);
    }
    return 0;
}

static int addr_from_win(const uint8_t *w, ULONG len, struct sockaddr_storage *a, socklen_t *al)
{
    memset(a, 0, sizeof *a);
    if (len >= 16 && *(const uint16_t *)w == W_AF_INET) {
        memcpy(a, w, 16);
        a->ss_family = AF_INET;
        *al = sizeof(struct sockaddr_in);
        return 0;
    }
    if (len >= 24 && *(const uint16_t *)w == W_AF_INET6) {
        memcpy(a, w, len < 28 ? len : 28);
        a->ss_family = AF_INET6;
        *al = sizeof(struct sockaddr_in6);
        return 0;
    }
    return -1;
}

static NTSTATUS eai_status(int e)
{
    switch (e) {
    case EAI_NONAME:   return WB_STATUS_WSA(WSAHOST_NOT_FOUND);
#ifdef EAI_NODATA
    case EAI_NODATA:   return WB_STATUS_WSA(WSANO_DATA);
#endif
#ifdef EAI_ADDRFAMILY
    case EAI_ADDRFAMILY: return WB_STATUS_WSA(WSANO_DATA);
#endif
    case EAI_AGAIN:    return WB_STATUS_WSA(WSATRY_AGAIN);
    case EAI_FAIL:     return WB_STATUS_WSA(WSANO_RECOVERY);
    case EAI_SERVICE:  return WB_STATUS_WSA(WSATYPE_NOT_FOUND);
    case EAI_FAMILY:   return WB_STATUS_WSA(WSAEAFNOSUPPORT);
    case EAI_SOCKTYPE: return WB_STATUS_WSA(WSAESOCKTNOSUPPORT);
    case EAI_MEMORY:   return WB_STATUS_WSA(WSA_NOT_ENOUGH_MEMORY);
    case EAI_BADFLAGS: return WB_STATUS_WSA(WSAEINVAL);
    default:           return WB_STATUS_WSA(WSANO_RECOVERY);
    }
}

static NTSTATUS net_getaddrinfo(const void *in, ULONG in_len, void *out, ULONG out_len, ULONG *ret)
{
    const wb_net_gai_in *q = in;
    if (!q || in_len < sizeof *q || in_len - sizeof *q < q->node_len + q->service_len) return STATUS_ACCESS_VIOLATION;
    const char *strs = (const char *)(q + 1);
    char *node = q->node_len ? strndup(strs, q->node_len) : NULL;
    char *serv = q->service_len ? strndup(strs + q->node_len, q->service_len) : NULL;

    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    int f = q->flags;
    if (f & 0x1)   hints.ai_flags |= AI_PASSIVE;
    if (f & 0x2)   hints.ai_flags |= AI_CANONNAME;
    if (f & 0x4)   hints.ai_flags |= AI_NUMERICHOST;
    if (f & 0x8)   hints.ai_flags |= AI_NUMERICSERV;
    if (f & 0x100) hints.ai_flags |= AI_ALL;
    if (f & 0x400) hints.ai_flags |= AI_ADDRCONFIG;
    if (f & 0x800) hints.ai_flags |= AI_V4MAPPED;
    hints.ai_family = fam_to_linux(q->family);
    if (hints.ai_family < 0) { free(node); free(serv); return eai_status(EAI_FAMILY); }
    hints.ai_socktype = q->socktype;
    hints.ai_protocol = q->protocol;

    /* Windows resolves "" like NULL, and "localhost" without asking DNS */
    int r = getaddrinfo(node && *node ? node : NULL, serv && *serv ? serv : NULL, &hints, &res);
    free(node);
    free(serv);
    if (r) return eai_status(r);

    ULONG count = 0;
    size_t canon = 0;
    for (struct addrinfo *a = res; a; a = a->ai_next)
        if (a->ai_family == AF_INET || a->ai_family == AF_INET6) count++;
    if (res && res->ai_canonname) canon = strlen(res->ai_canonname) + 1;
    ULONG need = (ULONG)(sizeof(wb_net_gai_out) + count * sizeof(wb_net_gai_entry) + canon);
    *ret = need;
    if (out_len < need || !out) { freeaddrinfo(res); return STATUS_BUFFER_TOO_SMALL; }
    wb_net_gai_out *o = out;
    o->count = 0;
    o->canon_off = 0;
    for (struct addrinfo *a = res; a; a = a->ai_next) {
        if (a->ai_family != AF_INET && a->ai_family != AF_INET6) continue;
        wb_net_gai_entry *e = &o->e[o->count++];
        memset(e, 0, sizeof *e);
        e->family = a->ai_family == AF_INET ? W_AF_INET : W_AF_INET6;
        e->socktype = a->ai_socktype;
        e->protocol = a->ai_protocol;
        e->addr_len = addr_to_win(a->ai_addr, e->addr);
    }
    if (canon) {
        o->canon_off = (ULONG)(sizeof(wb_net_gai_out) + count * sizeof(wb_net_gai_entry));
        memcpy((char *)out + o->canon_off, res->ai_canonname, canon);
    }
    freeaddrinfo(res);
    return STATUS_SUCCESS;
}

static NTSTATUS net_getnameinfo(const void *in, ULONG in_len, void *out, ULONG out_len, ULONG *ret)
{
    const wb_net_gni_in *q = in;
    if (!q || in_len < sizeof *q || !out || out_len < sizeof(wb_net_gni_out)) return STATUS_ACCESS_VIOLATION;
    struct sockaddr_storage a;
    socklen_t al;
    if (addr_from_win(q->addr, q->addr_len, &a, &al)) return WB_STATUS_WSA(WSAEAFNOSUPPORT);
    int fl = 0, f = q->flags;
    if (f & 0x01) fl |= NI_NOFQDN;
    if (f & 0x02) fl |= NI_NUMERICHOST;
    if (f & 0x04) fl |= NI_NAMEREQD;
    if (f & 0x08) fl |= NI_NUMERICSERV;
    if (f & 0x10) fl |= NI_DGRAM;
    wb_net_gni_out *o = out;
    int r = getnameinfo((struct sockaddr *)&a, al, o->host, sizeof o->host, o->serv, sizeof o->serv, fl);
    *ret = sizeof *o;
    return r ? eai_status(r) : STATUS_SUCCESS;
}

static int read_sys(const char *ifname, const char *what, char *buf, size_t cap)
{
    char path[128];
    snprintf(path, sizeof path, "/sys/class/net/%s/%s", ifname, what);
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    size_t n = fread(buf, 1, cap - 1, f);
    fclose(f);
    buf[n] = 0;
    while (n && (buf[n - 1] == '\n' || buf[n - 1] == ' ')) buf[--n] = 0;
    return (int)n;
}

/* interface carrying the IPv4 default route (/proc/net/route) */
static int default_route_if(char *name, size_t cap)
{
    FILE *f = fopen("/proc/net/route", "r");
    if (!f) return -1;
    char line[256];
    int found = -1;
    if (!fgets(line, sizeof line, f)) { fclose(f); return -1; }
    while (fgets(line, sizeof line, f)) {
        char ifn[64];
        unsigned dest, gw, flags, mask;
        if (sscanf(line, "%63s %x %x %x %*s %*s %*s %x", ifn, &dest, &gw, &flags, &mask) == 5 &&
            dest == 0 && mask == 0 && (flags & 1)) {
            snprintf(name, cap, "%s", ifn);
            found = 0;
            break;
        }
    }
    fclose(f);
    return found;
}

static int prefix_len(const struct sockaddr *m)
{
    if (!m) return 0;
    const uint8_t *b;
    int n;
    if (m->sa_family == AF_INET) { b = (const uint8_t *)&((const struct sockaddr_in *)m)->sin_addr; n = 4; }
    else if (m->sa_family == AF_INET6) { b = ((const struct sockaddr_in6 *)m)->sin6_addr.s6_addr; n = 16; }
    else return 0;
    int bits = 0;
    for (int i = 0; i < n; i++) for (int k = 7; k >= 0; k--) if (b[i] >> k & 1) bits++;
    return bits;
}

static NTSTATUS net_interfaces(void *out, ULONG out_len, ULONG *ret)
{
    struct ifaddrs *ifs;
    if (getifaddrs(&ifs) < 0) return STATUS_UNSUCCESSFUL;
    wb_net_if *list = NULL;
    ULONG n = 0;
    char defif[64] = "";
    default_route_if(defif, sizeof defif);

    for (struct ifaddrs *i = ifs; i; i = i->ifa_next) {
        ULONG k;
        for (k = 0; k < n && strcmp(list[k].name, i->ifa_name); k++) {}
        if (k == n) {
            wb_net_if *t = realloc(list, (n + 1) * sizeof *t);
            if (!t) break;
            list = t;
            wb_net_if *e = &list[n++];
            memset(e, 0, sizeof *e);
            snprintf(e->name, sizeof e->name, "%s", i->ifa_name);
            e->index = if_nametoindex(i->ifa_name);
            if (i->ifa_flags & IFF_UP) e->flags |= WB_NET_IF_UP;
            if (i->ifa_flags & IFF_RUNNING) e->flags |= WB_NET_IF_RUNNING;
            if (i->ifa_flags & IFF_LOOPBACK) e->flags |= WB_NET_IF_LOOPBACK;
            if (i->ifa_flags & IFF_MULTICAST) e->flags |= WB_NET_IF_MULTICAST;
            if (defif[0] && !strcmp(defif, i->ifa_name)) e->flags |= WB_NET_IF_DEFAULT;
            char buf[64];
            e->mtu = read_sys(i->ifa_name, "mtu", buf, sizeof buf) > 0 ? (ULONG)atoi(buf) : 1500;
            int arph = read_sys(i->ifa_name, "type", buf, sizeof buf) > 0 ? atoi(buf) : 1;
            char wl[8];
            if (i->ifa_flags & IFF_LOOPBACK) e->type = 24;
            else if (read_sys(i->ifa_name, "wireless/../phy80211/name", wl, sizeof wl) > 0 ||
                     read_sys(i->ifa_name, "phy80211/name", wl, sizeof wl) > 0) e->type = 71;
            else if (arph == 1) e->type = 6;
            else e->type = 131;                           /* tunnel / other */
            if (read_sys(i->ifa_name, "address", buf, sizeof buf) > 0) {
                unsigned m[6];
                if (sscanf(buf, "%x:%x:%x:%x:%x:%x", &m[0], &m[1], &m[2], &m[3], &m[4], &m[5]) == 6) {
                    for (int b = 0; b < 6; b++) e->mac[b] = (uint8_t)m[b];
                    e->mac_len = (m[0] | m[1] | m[2] | m[3] | m[4] | m[5]) ? 6 : 0;
                }
            }
            if (read_sys(i->ifa_name, "speed", buf, sizeof buf) > 0 && atoi(buf) > 0)
                e->speed = (uint64_t)atoi(buf) * 1000000ull;
        }
        wb_net_if *e = &list[k];
        if (i->ifa_addr && (i->ifa_addr->sa_family == AF_INET || i->ifa_addr->sa_family == AF_INET6) &&
            e->naddr < WB_NET_IF_ADDRS) {
            addr_to_win(i->ifa_addr, e->addr[e->naddr].addr);
            e->addr[e->naddr].prefix = (ULONG)prefix_len(i->ifa_netmask);
            e->naddr++;
        }
    }
    freeifaddrs(ifs);
    ULONG need = 8 + n * (ULONG)sizeof(wb_net_if);      /* count, padding, the 8-aligned array */
    *ret = need;
    NTSTATUS st = STATUS_SUCCESS;
    if (!out || out_len < need) st = STATUS_BUFFER_TOO_SMALL;
    else {
        *(ULONG *)out = n;
        ((ULONG *)out)[1] = 0;
        if (n) memcpy((char *)out + 8, list, n * sizeof *list);
    }
    free(list);
    return st;
}

static NTSTATUS net_dns(void *out, ULONG out_len, ULONG *ret)
{
    if (!out || out_len < sizeof(wb_net_dns)) { *ret = sizeof(wb_net_dns); return STATUS_BUFFER_TOO_SMALL; }
    wb_net_dns *d = out;
    memset(d, 0, sizeof *d);
    *ret = sizeof *d;
    FILE *f = fopen("/etc/resolv.conf", "r");
    if (!f) return STATUS_SUCCESS;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        char a[256];
        if (sscanf(line, "nameserver %255s", a) == 1 && d->count < 4) {
            uint8_t *w = d->addr[d->count];
            struct in_addr v4;
            struct in6_addr v6;
            if (inet_pton(AF_INET, a, &v4) == 1) {
                *(uint16_t *)w = W_AF_INET;
                *(uint16_t *)(w + 2) = htons(53);
                memcpy(w + 4, &v4, 4);
                d->count++;
            } else {
                char *pct = strchr(a, '%');
                if (pct) *pct = 0;
                if (inet_pton(AF_INET6, a, &v6) == 1) {
                    *(uint16_t *)w = W_AF_INET6;
                    *(uint16_t *)(w + 2) = htons(53);
                    memcpy(w + 8, &v6, 16);
                    d->count++;
                }
            }
        } else if ((sscanf(line, "search %255s", a) == 1 || sscanf(line, "domain %255s", a) == 1) && !d->domain[0]) {
            snprintf(d->domain, sizeof d->domain, "%s", a);
        }
    }
    fclose(f);
    return STATUS_SUCCESS;
}

/* source address and interface the host would use towards dest */
static NTSTATUS net_route(const void *in, ULONG in_len, void *out, ULONG out_len, ULONG *ret)
{
    if (!out || out_len < sizeof(wb_net_route)) { *ret = sizeof(wb_net_route); return STATUS_BUFFER_TOO_SMALL; }
    struct sockaddr_storage a;
    socklen_t al;
    if (!in || addr_from_win(in, in_len, &a, &al)) return STATUS_INVALID_PARAMETER;
    if (a.ss_family == AF_INET && !((struct sockaddr_in *)&a)->sin_port) ((struct sockaddr_in *)&a)->sin_port = htons(9);
    if (a.ss_family == AF_INET6 && !((struct sockaddr_in6 *)&a)->sin6_port) ((struct sockaddr_in6 *)&a)->sin6_port = htons(9);
    int fd = socket(a.ss_family, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return STATUS_UNSUCCESSFUL;
    NTSTATUS st = STATUS_SUCCESS;
    struct sockaddr_storage src;
    socklen_t sl = sizeof src;
    if (connect(fd, (struct sockaddr *)&a, al) < 0 || getsockname(fd, (struct sockaddr *)&src, &sl) < 0)
        st = (NTSTATUS)0xC000023C;                    /* STATUS_NETWORK_UNREACHABLE */
    close(fd);
    if (st) return st;
    wb_net_route *r = out;
    memset(r, 0, sizeof *r);
    ((struct sockaddr_in *)&src)->sin_port = 0;
    r->source_len = addr_to_win((struct sockaddr *)&src, r->source);
    struct ifaddrs *ifs;
    if (getifaddrs(&ifs) == 0) {
        for (struct ifaddrs *i = ifs; i; i = i->ifa_next) {
            if (!i->ifa_addr || i->ifa_addr->sa_family != src.ss_family) continue;
            int same = src.ss_family == AF_INET
                ? !memcmp(&((struct sockaddr_in *)i->ifa_addr)->sin_addr, &((struct sockaddr_in *)&src)->sin_addr, 4)
                : !memcmp(&((struct sockaddr_in6 *)i->ifa_addr)->sin6_addr, &((struct sockaddr_in6 *)&src)->sin6_addr, 16);
            if (same) { r->if_index = if_nametoindex(i->ifa_name); break; }
        }
        freeifaddrs(ifs);
    }
    *ret = sizeof *r;
    return STATUS_SUCCESS;
}

NTSTATUS wb_NtWbNetInfo(ULONG Op, PVOID In, ULONG InLength, PVOID Out, ULONG OutLength, PULONG ReturnLength)
{
    ULONG ret = 0;
    NTSTATUS st;
    switch (Op) {
    case WB_NET_GETADDRINFO: st = net_getaddrinfo(In, InLength, Out, OutLength, &ret); break;
    case WB_NET_GETNAMEINFO: st = net_getnameinfo(In, InLength, Out, OutLength, &ret); break;
    case WB_NET_INTERFACES:  st = net_interfaces(Out, OutLength, &ret); break;
    case WB_NET_DNS_SERVERS: st = net_dns(Out, OutLength, &ret); break;
    case WB_NET_BEST_ROUTE:  st = net_route(In, InLength, Out, OutLength, &ret); break;
    default:                 st = STATUS_INVALID_PARAMETER; break;
    }
    if (ReturnLength) *ReturnLength = ret;
    return st;
}
