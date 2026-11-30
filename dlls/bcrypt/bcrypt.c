/* bcrypt.c - CNG primitives (phase 8d): the system RNG, hashes and HMAC
 * (MD5, SHA-1, SHA-2) and PBKDF2. Hashing runs in the host's libcrypto
 * through NtWbUnixCall(WB_UNIX_CRYPTO); randomness is the host's getrandom.
 *
 * Symmetric ciphers, asymmetric keys and key agreement are not here yet:
 * opening those algorithms fails with STATUS_NOT_FOUND, which callers
 * treat as "not available on this system".
 *
 * The caller's hash object buffer (pbHashObject) is accepted and ignored:
 * the state lives in the host. ObjectLength still answers a plausible size.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "wb/minidll.h"
#include "wb/cryptinfo.h"

#define STATUS_INVALID_HANDLE     ((NTSTATUS)0xC0000008)
#define STATUS_INVALID_PARAMETER_ ((NTSTATUS)0xC000000D)
#define STATUS_NO_MEMORY_         ((NTSTATUS)0xC0000017)
#define STATUS_BUFFER_TOO_SMALL_  ((NTSTATUS)0xC0000023)
#define STATUS_NOT_SUPPORTED_     ((NTSTATUS)0xC00000BB)
#define STATUS_NOT_FOUND_         ((NTSTATUS)0xC0000225)

#define BCRYPT_ALG_HANDLE_HMAC_FLAG       0x00000008
#define BCRYPT_HASH_REUSABLE_FLAG         0x00000020
#define BCRYPT_USE_SYSTEM_PREFERRED_RNG   0x00000002

enum { K_ALG = 0x41474C47, K_HASH = 0x48415348 };          /* 'ALGG', 'HASH' */

typedef struct {
    ULONG magic;
    ULONG hash;               /* WB_HASH_*, 0 = RNG */
    ULONG hmac;
    ULONG flags;
    const WCHAR *name;
} alg_t;

typedef struct {
    ULONG    magic;
    alg_t   *alg;
    uint64_t h;
    ULONG    reusable;
} hash_t;

static const struct { const WCHAR *name; ULONG hash, digest, block; } algs[] = {
    { u"RNG",    0,              0,  0   },
    { u"MD4",    WB_HASH_MD4,    16, 64  },
    { u"MD5",    WB_HASH_MD5,    16, 64  },
    { u"SHA1",   WB_HASH_SHA1,   20, 64  },
    { u"SHA256", WB_HASH_SHA256, 32, 64  },
    { u"SHA384", WB_HASH_SHA384, 48, 128 },
    { u"SHA512", WB_HASH_SHA512, 64, 128 },
};

/* Windows 10 pseudo-handles: BCRYPT_*_ALG_HANDLE */
static alg_t pseudo[16];

static int wcsieq(const WCHAR *a, const WCHAR *b)
{
    for (;; a++, b++) {
        WCHAR x = *a >= 'a' && *a <= 'z' ? *a - 32 : *a, y = *b >= 'a' && *b <= 'z' ? *b - 32 : *b;
        if (x != y) return 0;
        if (!x) return 1;
    }
}

static int alg_index(ULONG hash)
{
    for (unsigned i = 0; i < sizeof algs / sizeof *algs; i++) if (algs[i].hash == hash) return (int)i;
    return 0;
}

static alg_t *get_alg(void *h)
{
    ULONG_PTR v = (ULONG_PTR)h;
    if (v && v < 0x100 && (v & 0xF) == 1) {
        static const ULONG map[16][2] = {           /* index = v >> 4: hash, hmac */
            { 0, 0 }, { WB_HASH_MD4, 0 }, { WB_HASH_MD5, 0 }, { WB_HASH_SHA1, 0 }, { WB_HASH_SHA256, 0 },
            { WB_HASH_SHA384, 0 }, { WB_HASH_SHA512, 0 }, { ~0u, 0 }, { 0, 0 } /* RNG */,
            { WB_HASH_MD5, 1 }, { WB_HASH_SHA1, 1 }, { WB_HASH_SHA256, 1 }, { WB_HASH_SHA384, 1 }, { WB_HASH_SHA512, 1 },
            { ~0u, 0 }, { ~0u, 0 } };
        ULONG i = (ULONG)(v >> 4);
        if (i == 0 || map[i][0] == ~0u) return NULL;  /* MD2, RC4 and the rest */
        alg_t *a = &pseudo[i];
        a->magic = K_ALG;
        a->hash = map[i][0];
        a->hmac = map[i][1];
        a->name = algs[alg_index(a->hash)].name;
        return a;
    }
    alg_t *a = h;
    return a && a->magic == K_ALG ? a : NULL;
}

static hash_t *get_hash(void *h)
{
    hash_t *x = h;
    return x && x->magic == K_HASH ? x : NULL;
}

static NTSTATUS host(ULONG f, void *p) { return NtWbUnixCall(WB_UNIX_CRYPTO, f, p); }

EXPORT NTSTATUS BCryptOpenAlgorithmProvider(void **out, const WCHAR *id, const WCHAR *impl, ULONG flags)
{
    (void)impl;
    if (!out || !id) return STATUS_INVALID_PARAMETER_;
    if (flags & ~(BCRYPT_ALG_HANDLE_HMAC_FLAG | BCRYPT_HASH_REUSABLE_FLAG)) return STATUS_INVALID_PARAMETER_;
    for (unsigned i = 0; i < sizeof algs / sizeof *algs; i++) {
        if (!wcsieq(id, algs[i].name)) continue;
        if ((flags & BCRYPT_ALG_HANDLE_HMAC_FLAG) && !algs[i].hash) return STATUS_INVALID_PARAMETER_;
        alg_t *a = heap_zalloc(sizeof *a);
        if (!a) return STATUS_NO_MEMORY_;
        a->magic = K_ALG;
        a->hash = algs[i].hash;
        a->hmac = (flags & BCRYPT_ALG_HANDLE_HMAC_FLAG) != 0;
        a->flags = flags;
        a->name = algs[i].name;
        *out = a;
        return STATUS_SUCCESS;
    }
    return STATUS_NOT_FOUND_;
}

EXPORT NTSTATUS BCryptCloseAlgorithmProvider(void *h, ULONG flags)
{
    (void)flags;
    alg_t *a = get_alg(h);
    if (!a) return STATUS_INVALID_HANDLE;
    if (a < pseudo || a >= pseudo + 16) { a->magic = 0; heap_free(a); }
    return STATUS_SUCCESS;
}

EXPORT NTSTATUS BCryptGenRandom(void *h, BYTE *buf, ULONG len, ULONG flags)
{
    if (!(flags & BCRYPT_USE_SYSTEM_PREFERRED_RNG)) {
        alg_t *a = get_alg(h);
        if (!a || a->hash) return STATUS_INVALID_HANDLE;
    } else if (h) return STATUS_INVALID_PARAMETER_;
    if (!buf && len) return STATUS_INVALID_PARAMETER_;
    wb_crypto_random r = { buf, len };
    return len ? host(WB_CRYPTO_RANDOM, &r) : STATUS_SUCCESS;
}

static NTSTATUS put_dword(BYTE *out, ULONG cb, ULONG *res, ULONG v)
{
    if (res) *res = 4;
    if (!out) return STATUS_SUCCESS;
    if (cb < 4) return STATUS_BUFFER_TOO_SMALL_;
    memcpy(out, &v, 4);
    return STATUS_SUCCESS;
}

static NTSTATUS get_prop(alg_t *a, const WCHAR *prop, BYTE *out, ULONG cb, ULONG *res)
{
    int i = alg_index(a->hash);
    if (wcsieq(prop, u"AlgorithmName")) {
        ULONG n = (ULONG)(wcslen(a->name) + 1) * 2;
        if (res) *res = n;
        if (!out) return STATUS_SUCCESS;
        if (cb < n) return STATUS_BUFFER_TOO_SMALL_;
        memcpy(out, a->name, n);
        return STATUS_SUCCESS;
    }
    if (!a->hash) return STATUS_NOT_SUPPORTED_;
    if (wcsieq(prop, u"HashDigestLength")) return put_dword(out, cb, res, algs[i].digest);
    if (wcsieq(prop, u"HashBlockLength")) return put_dword(out, cb, res, algs[i].block);
    if (wcsieq(prop, u"ObjectLength")) return put_dword(out, cb, res, 0x200);
    return STATUS_NOT_SUPPORTED_;
}

EXPORT NTSTATUS BCryptGetProperty(void *h, const WCHAR *prop, BYTE *out, ULONG cb, ULONG *res, ULONG flags)
{
    (void)flags;
    if (!prop || !res) return STATUS_INVALID_PARAMETER_;
    hash_t *x = get_hash(h);
    alg_t *a = x ? x->alg : get_alg(h);
    if (!a) return STATUS_INVALID_HANDLE;
    return get_prop(a, prop, out, cb, res);
}

EXPORT NTSTATUS BCryptSetProperty(void *h, const WCHAR *prop, BYTE *in, ULONG cb, ULONG flags)
{
    (void)prop; (void)in; (void)cb; (void)flags;
    return get_alg(h) || get_hash(h) ? STATUS_NOT_SUPPORTED_ : STATUS_INVALID_HANDLE;
}

EXPORT NTSTATUS BCryptCreateHash(void *halg, void **out, BYTE *obj, ULONG objlen, BYTE *key, ULONG keylen, ULONG flags)
{
    (void)obj; (void)objlen;
    alg_t *a = get_alg(halg);
    if (!a) return STATUS_INVALID_HANDLE;
    if (!out || !a->hash) return STATUS_INVALID_PARAMETER_;
    if (flags & ~BCRYPT_HASH_REUSABLE_FLAG) return STATUS_INVALID_PARAMETER_;
    hash_t *x = heap_zalloc(sizeof *x);
    if (!x) return STATUS_NO_MEMORY_;
    wb_crypto_hash p = { 0 };
    p.alg = a->hash;
    p.hmac = a->hmac;
    p.data = key;
    p.len = a->hmac ? keylen : 0;
    NTSTATUS st = host(WB_CRYPTO_HASH_NEW, &p);
    if (!NT_SUCCESS(st)) { heap_free(x); return st == STATUS_NOT_SUPPORTED_ ? STATUS_NOT_FOUND_ : st; }
    x->magic = K_HASH;
    x->alg = a;
    x->h = p.handle;
    x->reusable = ((flags | a->flags) & BCRYPT_HASH_REUSABLE_FLAG) != 0;
    *out = x;
    return STATUS_SUCCESS;
}

EXPORT NTSTATUS BCryptHashData(void *h, BYTE *in, ULONG len, ULONG flags)
{
    (void)flags;
    hash_t *x = get_hash(h);
    if (!x) return STATUS_INVALID_HANDLE;
    if (!in && len) return STATUS_INVALID_PARAMETER_;
    wb_crypto_hash p = { 0 };
    p.handle = x->h;
    p.data = in;
    p.len = len;
    return host(WB_CRYPTO_HASH_UPDATE, &p);
}

EXPORT NTSTATUS BCryptFinishHash(void *h, BYTE *out, ULONG len, ULONG flags)
{
    (void)flags;
    hash_t *x = get_hash(h);
    if (!x) return STATUS_INVALID_HANDLE;
    if (!out || len != algs[alg_index(x->alg->hash)].digest) return STATUS_INVALID_PARAMETER_;
    BYTE tmp[64];
    wb_crypto_hash p = { 0 };
    p.handle = x->h;
    p.out = tmp;
    NTSTATUS st = host(WB_CRYPTO_HASH_FINISH, &p);
    if (NT_SUCCESS(st)) memcpy(out, tmp, len);
    return st;
}

EXPORT NTSTATUS BCryptDuplicateHash(void *h, void **out, BYTE *obj, ULONG objlen, ULONG flags)
{
    (void)obj; (void)objlen; (void)flags;
    hash_t *x = get_hash(h);
    if (!x) return STATUS_INVALID_HANDLE;
    if (!out) return STATUS_INVALID_PARAMETER_;
    hash_t *n = heap_alloc(sizeof *n);
    if (!n) return STATUS_NO_MEMORY_;
    wb_crypto_hash p = { 0 };
    p.handle = x->h;
    NTSTATUS st = host(WB_CRYPTO_HASH_DUP, &p);
    if (!NT_SUCCESS(st)) { heap_free(n); return st; }
    *n = *x;
    n->h = p.handle;
    *out = n;
    return STATUS_SUCCESS;
}

EXPORT NTSTATUS BCryptDestroyHash(void *h)
{
    hash_t *x = get_hash(h);
    if (!x) return STATUS_INVALID_HANDLE;
    wb_crypto_hash p = { 0 };
    p.handle = x->h;
    host(WB_CRYPTO_HASH_FREE, &p);
    x->magic = 0;
    heap_free(x);
    return STATUS_SUCCESS;
}

EXPORT NTSTATUS BCryptHash(void *halg, BYTE *key, ULONG keylen, BYTE *in, ULONG inlen, BYTE *out, ULONG outlen)
{
    void *h;
    NTSTATUS st = BCryptCreateHash(halg, &h, NULL, 0, key, keylen, 0);
    if (!NT_SUCCESS(st)) return st;
    st = BCryptHashData(h, in, inlen, 0);
    if (NT_SUCCESS(st)) st = BCryptFinishHash(h, out, outlen, 0);
    BCryptDestroyHash(h);
    return st;
}

/* PBKDF2 (RFC 8018) over the HMAC handle's hash */
EXPORT NTSTATUS BCryptDeriveKeyPBKDF2(void *halg, BYTE *pass, ULONG passlen, BYTE *salt, ULONG saltlen,
                                      ULONGLONG iter, BYTE *out, ULONG outlen, ULONG flags)
{
    (void)flags;
    alg_t *a = get_alg(halg);
    if (!a) return STATUS_INVALID_HANDLE;
    if (!a->hmac || !iter || !out) return STATUS_INVALID_PARAMETER_;
    ULONG dl = algs[alg_index(a->hash)].digest;
    BYTE u[64], t[64];
    void *h;
    NTSTATUS st = BCryptCreateHash(a, &h, NULL, 0, pass, passlen, BCRYPT_HASH_REUSABLE_FLAG);
    if (!NT_SUCCESS(st)) return st;
    for (ULONG block = 1, done = 0; done < outlen && NT_SUCCESS(st); block++) {
        BYTE be[4] = { (BYTE)(block >> 24), (BYTE)(block >> 16), (BYTE)(block >> 8), (BYTE)block };
        st = BCryptHashData(h, salt, saltlen, 0);
        if (NT_SUCCESS(st)) st = BCryptHashData(h, be, 4, 0);
        if (NT_SUCCESS(st)) st = BCryptFinishHash(h, u, dl, 0);
        memcpy(t, u, dl);
        for (ULONGLONG i = 1; i < iter && NT_SUCCESS(st); i++) {
            st = BCryptHashData(h, u, dl, 0);
            if (NT_SUCCESS(st)) st = BCryptFinishHash(h, u, dl, 0);
            for (ULONG j = 0; j < dl; j++) t[j] ^= u[j];
        }
        ULONG n = outlen - done < dl ? outlen - done : dl;
        memcpy(out + done, t, n);
        done += n;
    }
    BCryptDestroyHash(h);
    return st;
}

EXPORT NTSTATUS BCryptEnumAlgorithms(ULONG ops, ULONG *count, void **list, ULONG flags)
{
    (void)ops; (void)flags;
    if (!count || !list) return STATUS_INVALID_PARAMETER_;
    ULONG n = sizeof algs / sizeof *algs;
    struct { const WCHAR *name; ULONG cls; ULONG flags; } *l = heap_zalloc(n * sizeof *l);
    if (!l) return STATUS_NO_MEMORY_;
    for (ULONG i = 0; i < n; i++) {
        l[i].name = algs[i].name;
        l[i].cls = algs[i].hash ? 2 /* BCRYPT_HASH_INTERFACE */ : 6 /* BCRYPT_RNG_INTERFACE */;
    }
    *count = n;
    *list = l;
    return STATUS_SUCCESS;
}

EXPORT void BCryptFreeBuffer(void *p) { heap_free(p); }
