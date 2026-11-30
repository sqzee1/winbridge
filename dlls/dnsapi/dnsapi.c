/* dnsapi.c - DnsQuery for address records over the host's resolver
 * (NtWbNetInfo getaddrinfo). Other record types answer "no records".
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "wb/minidll.h"
#include "wb/afd.h"

#define DNS_TYPE_A    1
#define DNS_TYPE_AAAA 28
#define DNS_ERROR_RCODE_NAME_ERROR 9003
#define DNS_INFO_NO_RECORDS        9501
#define DNS_ERROR_RCODE_SERVER_FAILURE 9002
#define ERROR_INVALID_PARAMETER 87
#define ERROR_OUTOFMEMORY 14
#define CP_UTF8 65001

typedef struct DnsRecordW {
    struct DnsRecordW *pNext;
    WCHAR *pName;
    WORD   wType, wDataLength;
    DWORD  Flags;                                     /* Section:2 Delete:1 CharSet:2 Unused:3 Reserved:24 */
    DWORD  dwTtl, dwReserved;
    union { DWORD a; BYTE aaaa[16]; BYTE pad[40]; } Data;
} DNS_RECORDW;

/* the host's getaddrinfo for one family; 0 or a DNS error */
static DWORD lookup(const char *name, int family, wb_net_gai_out **out)
{
    ULONG nl = 0;
    while (name[nl]) nl++;
    ULONG in_len = (ULONG)sizeof(wb_net_gai_in) + nl;
    wb_net_gai_in *in = heap_alloc(in_len);
    if (!in) return ERROR_OUTOFMEMORY;
    in->flags = 0;
    in->family = family;
    in->socktype = 1;                                 /* one entry per address */
    in->protocol = 0;
    in->node_len = nl;
    in->service_len = 0;
    memcpy(in + 1, name, nl);
    ULONG cap = 4096, need = 0;
    DWORD err = DNS_ERROR_RCODE_SERVER_FAILURE;
    for (int tries = 0; tries < 4; tries++) {
        void *buf = heap_alloc(cap);
        if (!buf) { err = ERROR_OUTOFMEMORY; break; }
        NTSTATUS st = NtWbNetInfo(WB_NET_GETADDRINFO, in, in_len, buf, cap, &need);
        if (NT_SUCCESS(st)) { *out = buf; heap_free(in); return 0; }
        heap_free(buf);
        if (st == STATUS_BUFFER_TOO_SMALL) { cap = need; continue; }
        ULONG e = (ULONG)st & 0xFFFF;
        err = e == 11001 ? DNS_ERROR_RCODE_NAME_ERROR : e == 11004 ? DNS_INFO_NO_RECORDS : DNS_ERROR_RCODE_SERVER_FAILURE;
        break;
    }
    heap_free(in);
    return err;
}

EXPORT DWORD DnsQuery_W(const WCHAR *name, WORD type, DWORD options, void *extra, DNS_RECORDW **results, void *reserved)
{
    (void)options; (void)extra; (void)reserved;
    if (!name || !results) return ERROR_INVALID_PARAMETER;
    *results = NULL;
    if (type != DNS_TYPE_A && type != DNS_TYPE_AAAA) return DNS_INFO_NO_RECORDS;
    int n8 = WideCharToMultiByte(CP_UTF8, 0, name, -1, NULL, 0, NULL, NULL);
    char *a = n8 > 0 ? heap_alloc((SIZE_T)n8) : NULL;
    if (!a) return ERROR_OUTOFMEMORY;
    WideCharToMultiByte(CP_UTF8, 0, name, -1, a, n8, NULL, NULL);
    wb_net_gai_out *r;
    DWORD err = lookup(a, type == DNS_TYPE_A ? 2 : 23, &r);
    heap_free(a);
    if (err) return err;
    SIZE_T nl = (wcslen(name) + 1) * 2;
    DNS_RECORDW *head = NULL, **tail = &head;
    for (ULONG i = 0; i < r->count; i++) {
        DNS_RECORDW *rec = heap_zalloc(sizeof *rec + nl);
        if (!rec) break;
        rec->pName = (WCHAR *)(rec + 1);
        memcpy(rec->pName, name, nl);
        rec->wType = type;
        rec->Flags = 1 /* DnsSectionAnswer */ | (1 << 3) /* DnsCharSetUnicode */;
        rec->dwTtl = 300;
        if (type == DNS_TYPE_A) { rec->wDataLength = 4; memcpy(&rec->Data.a, r->e[i].addr + 4, 4); }
        else { rec->wDataLength = 16; memcpy(rec->Data.aaaa, r->e[i].addr + 8, 16); }
        *tail = rec;
        tail = &rec->pNext;
    }
    heap_free(r);
    if (!head) return DNS_INFO_NO_RECORDS;
    *results = head;
    return 0;
}

EXPORT DWORD DnsQuery_UTF8(const char *name, WORD type, DWORD options, void *extra, DNS_RECORDW **results, void *reserved)
{
    if (!name) return ERROR_INVALID_PARAMETER;
    int n = MultiByteToWideChar(CP_UTF8, 0, name, -1, NULL, 0);
    WCHAR *w = n > 0 ? heap_alloc((SIZE_T)n * 2) : NULL;
    if (!w) return ERROR_OUTOFMEMORY;
    MultiByteToWideChar(CP_UTF8, 0, name, -1, w, n);
    DWORD r = DnsQuery_W(w, type, options, extra, results, reserved);
    heap_free(w);
    return r;
}

/* DnsFreeFlat 0, DnsFreeRecordList 1, DnsFreeParsedMessageFields 2 */
EXPORT void DnsFree(void *data, int how)
{
    if (how == 1) {
        DNS_RECORDW *r = data;
        while (r) { DNS_RECORDW *n = r->pNext; heap_free(r); r = n; }
    } else heap_free(data);
}

EXPORT void DnsRecordListFree(void *data, int how) { DnsFree(data, how ? how : 1); }
