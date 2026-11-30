/* rpcrt4.c - the UUID helpers of the RPC runtime (phase 8e). No RPC:
 * programs that link rpcrt4 for UuidCreate get random version 4 UUIDs
 * from the host's RNG and the string conversions.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "wb/minidll.h"
#include "wb/cryptinfo.h"

typedef GUID UUID;
typedef LONG RPC_STATUS;

#define RPC_S_OK                  0
#define RPC_S_OUT_OF_MEMORY       14
#define RPC_S_INVALID_STRING_UUID 1705
#define RPC_S_UUID_LOCAL_ONLY     1824

EXPORT RPC_STATUS UuidCreate(UUID *u)
{
    if (!u) return RPC_S_INVALID_STRING_UUID;
    wb_crypto_random r = { u, sizeof *u };
    NtWbUnixCall(WB_UNIX_CRYPTO, WB_CRYPTO_RANDOM, &r);
    u->Data3 = (WORD)((u->Data3 & 0x0FFF) | 0x4000);
    u->Data4[0] = (BYTE)((u->Data4[0] & 0x3F) | 0x80);
    return RPC_S_OK;
}

/* version 1 needs a MAC address; Windows itself answers LOCAL_ONLY when it
 * has none, which callers accept */
EXPORT RPC_STATUS UuidCreateSequential(UUID *u)
{
    UuidCreate(u);
    return RPC_S_UUID_LOCAL_ONLY;
}

EXPORT RPC_STATUS UuidCreateNil(UUID *u)
{
    memset(u, 0, sizeof *u);
    return RPC_S_OK;
}

static int is_nil(const UUID *u)
{
    static const UUID nil;
    return !u || guid_eq(u, &nil);
}

EXPORT int UuidIsNil(UUID *u, RPC_STATUS *st)
{
    if (st) *st = RPC_S_OK;
    return is_nil(u);
}

static int cmp(const UUID *a, const UUID *b)
{
    static const UUID nil;
    if (!a) a = &nil;
    if (!b) b = &nil;
    if (a->Data1 != b->Data1) return a->Data1 < b->Data1 ? -1 : 1;
    if (a->Data2 != b->Data2) return a->Data2 < b->Data2 ? -1 : 1;
    if (a->Data3 != b->Data3) return a->Data3 < b->Data3 ? -1 : 1;
    for (int i = 0; i < 8; i++)
        if (a->Data4[i] != b->Data4[i]) return a->Data4[i] < b->Data4[i] ? -1 : 1;
    return 0;
}

EXPORT int UuidCompare(UUID *a, UUID *b, RPC_STATUS *st)
{
    if (st) *st = RPC_S_OK;
    return cmp(a, b);
}

EXPORT int UuidEqual(UUID *a, UUID *b, RPC_STATUS *st)
{
    if (st) *st = RPC_S_OK;
    return !cmp(a, b);
}

EXPORT unsigned short UuidHash(UUID *u, RPC_STATUS *st)
{
    if (st) *st = RPC_S_OK;
    if (!u) return 0;
    const BYTE *p = (const BYTE *)u;
    unsigned short h = 0;
    for (int i = 0; i < 16; i++) h = (unsigned short)(h * 31 + p[i]);
    return h;
}

/* "xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx", lowercase, as rpcrt4 writes it */
static void format(const UUID *u, char out[37])
{
    static const char hx[] = "0123456789abcdef";
    char *p = out;
    for (int i = 7; i >= 0; i--) *p++ = hx[(u->Data1 >> (i * 4)) & 15];
    *p++ = '-';
    for (int i = 3; i >= 0; i--) *p++ = hx[(u->Data2 >> (i * 4)) & 15];
    *p++ = '-';
    for (int i = 3; i >= 0; i--) *p++ = hx[(u->Data3 >> (i * 4)) & 15];
    *p++ = '-';
    for (int i = 0; i < 8; i++) {
        if (i == 2) *p++ = '-';
        *p++ = hx[u->Data4[i] >> 4];
        *p++ = hx[u->Data4[i] & 15];
    }
    *p = 0;
}

EXPORT RPC_STATUS UuidToStringA(const UUID *u, char **out)
{
    if (!out) return RPC_S_INVALID_STRING_UUID;
    char *s = heap_alloc(37);
    if (!s) return RPC_S_OUT_OF_MEMORY;
    static const UUID nil;
    format(u ? u : &nil, s);
    *out = s;
    return RPC_S_OK;
}

EXPORT RPC_STATUS UuidToStringW(const UUID *u, WCHAR **out)
{
    if (!out) return RPC_S_INVALID_STRING_UUID;
    WCHAR *w = heap_alloc(37 * sizeof(WCHAR));
    if (!w) return RPC_S_OUT_OF_MEMORY;
    char a[37];
    static const UUID nil;
    format(u ? u : &nil, a);
    for (int i = 0; i < 37; i++) w[i] = (WCHAR)a[i];
    *out = w;
    return RPC_S_OK;
}

EXPORT RPC_STATUS RpcStringFreeA(char **s) { if (s) { heap_free(*s); *s = NULL; } return RPC_S_OK; }
EXPORT RPC_STATUS RpcStringFreeW(WCHAR **s) { if (s) { heap_free(*s); *s = NULL; } return RPC_S_OK; }

static int hexval(unsigned c)
{
    if (c >= '0' && c <= '9') return (int)c - '0';
    if (c >= 'a' && c <= 'f') return (int)c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return (int)c - 'A' + 10;
    return -1;
}

static RPC_STATUS parse(const unsigned *s, UUID *u)     /* s: 37 code points, NUL-terminated at 36 */
{
    static const int dash[4] = { 8, 13, 18, 23 };
    for (int i = 0; i < 4; i++) if (s[dash[i]] != '-') return RPC_S_INVALID_STRING_UUID;
    if (s[36]) return RPC_S_INVALID_STRING_UUID;
    BYTE b[16];
    int k = 0;
    for (int i = 0; i < 36; ) {
        if (s[i] == '-') { i++; continue; }
        int h = hexval(s[i]), l = hexval(s[i + 1]);
        if (h < 0 || l < 0) return RPC_S_INVALID_STRING_UUID;
        b[k++] = (BYTE)(h << 4 | l);
        i += 2;
    }
    u->Data1 = (DWORD)b[0] << 24 | (DWORD)b[1] << 16 | (DWORD)b[2] << 8 | b[3];
    u->Data2 = (WORD)(b[4] << 8 | b[5]);
    u->Data3 = (WORD)(b[6] << 8 | b[7]);
    memcpy(u->Data4, b + 8, 8);
    return RPC_S_OK;
}

EXPORT RPC_STATUS UuidFromStringA(const char *s, UUID *u)
{
    if (!u) return RPC_S_INVALID_STRING_UUID;
    if (!s) return UuidCreateNil(u);
    unsigned c[37];
    for (int i = 0; i < 37; i++) { c[i] = (BYTE)s[i]; if (!s[i] && i < 36) return RPC_S_INVALID_STRING_UUID; }
    return parse(c, u);
}

EXPORT RPC_STATUS UuidFromStringW(const WCHAR *s, UUID *u)
{
    if (!u) return RPC_S_INVALID_STRING_UUID;
    if (!s) return UuidCreateNil(u);
    unsigned c[37];
    for (int i = 0; i < 37; i++) { c[i] = s[i]; if (!s[i] && i < 36) return RPC_S_INVALID_STRING_UUID; }
    return parse(c, u);
}
