/* crypt.c - the legacy CryptoAPI provider calls and the credential
 * manager (phase 8d).
 *
 * CryptAcquireContext opens a provider with no persisted keys: random
 * numbers and hashes work (on the host's libcrypto, as in bcrypt); key
 * generation, import and export fail with NTE_BAD_ALGID / NTE_NO_KEY,
 * which programs that only want hashes or randomness never see.
 *
 * Credentials live in the prefix's registry under
 * HKCU\Software\WinBridge\Credentials, one REG_BINARY value per
 * "<type>:<target>", the record sealed with CryptProtectData (crypt32 is
 * loaded on first use; crypt32 links against advapi32, so not the other
 * way round). Value names are case-insensitive, as target names are.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "wb/ntdllapi.h"
#include "wb/wintypes.h"
#include "wb/cryptinfo.h"

#define ADV __attribute__((used))
typedef HANDLE HKEY, *PHKEY;
typedef LONG LSTATUS;
typedef ULONG_PTR HCRYPTPROV, HCRYPTHASH, HCRYPTKEY;
typedef struct { DWORD dwLowDateTime, dwHighDateTime; } FILETIME_;

__declspec(dllimport) void    SetLastError(DWORD);
__declspec(dllimport) HLOCAL  LocalAlloc(UINT, SIZE_T);
__declspec(dllimport) HLOCAL  LocalFree(HLOCAL);
__declspec(dllimport) HMODULE LoadLibraryW(LPCWSTR);
__declspec(dllimport) FARPROC GetProcAddress(HMODULE, const char *);
__declspec(dllimport) void    GetSystemTimeAsFileTime(FILETIME_ *);
__declspec(dllimport) int     MultiByteToWideChar(UINT, DWORD, const char *, int, LPWSTR, int);
__declspec(dllimport) int     WideCharToMultiByte(UINT, DWORD, LPCWSTR, int, char *, int, const char *, BOOL *);

LSTATUS RegCreateKeyExW(HKEY, LPCWSTR, DWORD, LPWSTR, DWORD, ACCESS_MASK, void *, PHKEY, LPDWORD);
LSTATUS RegOpenKeyExW(HKEY, LPCWSTR, DWORD, ACCESS_MASK, PHKEY);
LSTATUS RegQueryValueExW(HKEY, LPCWSTR, LPDWORD, LPDWORD, BYTE *, LPDWORD);
LSTATUS RegSetValueExW(HKEY, LPCWSTR, DWORD, DWORD, const BYTE *, DWORD);
LSTATUS RegDeleteValueW(HKEY, LPCWSTR);
LSTATUS RegEnumValueW(HKEY, DWORD, LPWSTR, LPDWORD, LPDWORD, LPDWORD, BYTE *, LPDWORD);
LSTATUS RegCloseKey(HKEY);

void  *memcpy(void *d, const void *s, size_t n);
void  *memset(void *d, int c, size_t n);
size_t wcslen(const WCHAR *s);

#define ERROR_INVALID_PARAMETER   87
#define ERROR_MORE_DATA           234
#define ERROR_NO_MORE_ITEMS       259
#define ERROR_INVALID_FLAGS       1004
#define ERROR_NOT_FOUND           1168
#define ERROR_NOT_ENOUGH_MEMORY_  8
#define NTE_BAD_HASH              0x80090002
#define NTE_BAD_KEY               0x80090003
#define NTE_BAD_ALGID             0x80090008
#define NTE_BAD_HASH_STATE        0x8009000C
#define NTE_NO_KEY                0x8009000D
#define NTE_BAD_FLAGS             0x80090009
#define NTE_BAD_UID               0x80090001
#define NTE_BAD_TYPE              0x8009000A
#define NTE_BAD_PROV_TYPE         0x80090014

static HANDLE heap(void)
{
    uint8_t *t;
    __asm__ volatile("mov %%gs:0x30, %0" : "=r"(t));
    return *(HANDLE *)(*(uint8_t **)(t + 0x60) + PEB_PROCESS_HEAP_OFF);
}
static void *alloc(SIZE_T n) { return RtlAllocateHeap(heap(), 0, n); }
static void  release(void *p) { if (p) RtlFreeHeap(heap(), 0, p); }

static NTSTATUS host(ULONG f, void *p) { return NtWbUnixCall(WB_UNIX_CRYPTO, f, p); }

/* ---------------- providers ---------------- */
#define CRYPT_VERIFYCONTEXT 0xF0000000
#define CRYPT_NEWKEYSET     0x00000008
#define CRYPT_DELETEKEYSET  0x00000010
#define CRYPT_MACHINE_KEYSET 0x00000020
#define CRYPT_SILENT        0x00000040

enum { PROV_MAGIC = 0x50524F56, HASH_MAGIC = 0x48415348 };

typedef struct {
    DWORD magic;
    LONG  refs;
    DWORD type;
    WCHAR container[64];
} prov;

static const struct { const WCHAR *name; DWORD type; } providers[] = {
    { u"Microsoft Base Cryptographic Provider v1.0", 1 },
    { u"Microsoft Enhanced Cryptographic Provider v1.0", 1 },
    { u"Microsoft Enhanced RSA and AES Cryptographic Provider", 24 },
    { u"Microsoft Strong Cryptographic Provider", 1 },
};

static prov *get_prov(HCRYPTPROV h)
{
    prov *p = (prov *)h;
    return p && p->magic == PROV_MAGIC ? p : NULL;
}

ADV BOOL CryptAcquireContextW(HCRYPTPROV *out, LPCWSTR container, LPCWSTR provider, DWORD type, DWORD flags)
{
    (void)provider;
    if (!out) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    *out = 0;
    if (flags & ~(CRYPT_VERIFYCONTEXT | CRYPT_NEWKEYSET | CRYPT_DELETEKEYSET | CRYPT_MACHINE_KEYSET | CRYPT_SILENT)) {
        SetLastError(NTE_BAD_FLAGS);
        return FALSE;
    }
    if (!type || type > 24) { SetLastError(NTE_BAD_PROV_TYPE); return FALSE; }
    if (flags & CRYPT_DELETEKEYSET) return TRUE;        /* nothing persisted, nothing to delete */
    prov *p = alloc(sizeof *p);
    if (!p) { SetLastError(ERROR_NOT_ENOUGH_MEMORY_); return FALSE; }
    memset(p, 0, sizeof *p);
    p->magic = PROV_MAGIC;
    p->refs = 1;
    p->type = type;
    if (container) {
        size_t n = wcslen(container);
        if (n > 63) n = 63;
        memcpy(p->container, container, n * 2);
    }
    *out = (HCRYPTPROV)p;
    return TRUE;
}

static WCHAR *a_to_w(const char *s)
{
    if (!s) return NULL;
    int n = MultiByteToWideChar(0, 0, s, -1, NULL, 0);
    WCHAR *w = n > 0 ? alloc((SIZE_T)n * 2) : NULL;
    if (w) MultiByteToWideChar(0, 0, s, -1, w, n);
    return w;
}

ADV BOOL CryptAcquireContextA(HCRYPTPROV *out, const char *container, const char *provider, DWORD type, DWORD flags)
{
    WCHAR *c = a_to_w(container), *p = a_to_w(provider);
    BOOL r = CryptAcquireContextW(out, c, p, type, flags);
    release(c);
    release(p);
    return r;
}

ADV BOOL CryptContextAddRef(HCRYPTPROV h, DWORD *reserved, DWORD flags)
{
    (void)reserved; (void)flags;
    prov *p = get_prov(h);
    if (!p) { SetLastError(NTE_BAD_UID); return FALSE; }
    __atomic_add_fetch(&p->refs, 1, __ATOMIC_ACQ_REL);
    return TRUE;
}

ADV BOOL CryptReleaseContext(HCRYPTPROV h, DWORD flags)
{
    (void)flags;
    prov *p = get_prov(h);
    if (!p) { SetLastError(NTE_BAD_UID); return FALSE; }
    if (!__atomic_sub_fetch(&p->refs, 1, __ATOMIC_ACQ_REL)) { p->magic = 0; release(p); }
    return TRUE;
}

ADV BOOL CryptGenRandom(HCRYPTPROV h, DWORD len, BYTE *buf)
{
    if (!get_prov(h)) { SetLastError(NTE_BAD_UID); return FALSE; }
    wb_crypto_random r = { buf, len };
    host(WB_CRYPTO_RANDOM, &r);
    return TRUE;
}

#define PP_ENUMALGS    1
#define PP_ENUMCONTAINERS 2
#define PP_IMPTYPE     3
#define PP_NAME        4
#define PP_VERSION     5
#define PP_CONTAINER   6
#define PP_PROVTYPE    16
#define PP_UNIQUE_CONTAINER 36

static BOOL put(BYTE *data, DWORD *len, const void *src, DWORD n)
{
    if (!len) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    if (!data) { *len = n; return TRUE; }
    if (*len < n) { *len = n; SetLastError(ERROR_MORE_DATA); return FALSE; }
    memcpy(data, src, n);
    *len = n;
    return TRUE;
}

ADV BOOL CryptGetProvParam(HCRYPTPROV h, DWORD param, BYTE *data, DWORD *len, DWORD flags)
{
    (void)flags;
    prov *p = get_prov(h);
    if (!p) { SetLastError(NTE_BAD_UID); return FALSE; }
    char a[128];
    DWORD v;
    switch (param) {
    case PP_NAME: {
        const WCHAR *n = p->type == 24 ? providers[2].name : providers[1].name;
        int k = WideCharToMultiByte(0, 0, n, -1, a, sizeof a, NULL, NULL);
        return put(data, len, a, (DWORD)k);
    }
    case PP_CONTAINER:
    case PP_UNIQUE_CONTAINER: {
        int k = WideCharToMultiByte(0, 0, p->container, -1, a, sizeof a, NULL, NULL);
        return put(data, len, a, (DWORD)k);
    }
    case PP_PROVTYPE: v = p->type; return put(data, len, &v, 4);
    case PP_VERSION:  v = 0x200;   return put(data, len, &v, 4);
    case PP_IMPTYPE:  v = 2;       return put(data, len, &v, 4);   /* CRYPT_IMPL_SOFTWARE */
    }
    SetLastError(ERROR_NO_MORE_ITEMS);
    return FALSE;
}

ADV BOOL CryptSetProvParam(HCRYPTPROV h, DWORD param, const BYTE *data, DWORD flags)
{
    (void)param; (void)data; (void)flags;
    if (!get_prov(h)) { SetLastError(NTE_BAD_UID); return FALSE; }
    return TRUE;
}

ADV BOOL CryptEnumProvidersW(DWORD index, DWORD *reserved, DWORD flags, DWORD *type, LPWSTR name, DWORD *cb)
{
    (void)reserved; (void)flags;
    if (index >= sizeof providers / sizeof providers[0]) { SetLastError(ERROR_NO_MORE_ITEMS); return FALSE; }
    if (type) *type = providers[index].type;
    DWORD n = (DWORD)(wcslen(providers[index].name) + 1) * 2;
    return put((BYTE *)name, cb, providers[index].name, n);
}

ADV BOOL CryptEnumProvidersA(DWORD index, DWORD *reserved, DWORD flags, DWORD *type, char *name, DWORD *cb)
{
    (void)reserved; (void)flags;
    if (index >= sizeof providers / sizeof providers[0]) { SetLastError(ERROR_NO_MORE_ITEMS); return FALSE; }
    if (type) *type = providers[index].type;
    char a[128];
    int k = WideCharToMultiByte(0, 0, providers[index].name, -1, a, sizeof a, NULL, NULL);
    return put((BYTE *)name, cb, a, (DWORD)k);
}

ADV BOOL CryptGetDefaultProviderW(DWORD type, DWORD *reserved, DWORD flags, LPWSTR name, DWORD *cb)
{
    (void)reserved; (void)flags;
    const WCHAR *n = type == 24 ? providers[2].name : type == 1 ? providers[1].name : NULL;
    if (!n) { SetLastError(NTE_BAD_PROV_TYPE); return FALSE; }
    return put((BYTE *)name, cb, n, (DWORD)(wcslen(n) + 1) * 2);
}

/* ---------------- hashes ---------------- */
#define CALG_MD4     0x8002
#define CALG_MD5     0x8003
#define CALG_SHA1    0x8004
#define CALG_SHA_256 0x800C
#define CALG_SHA_384 0x800D
#define CALG_SHA_512 0x800E
#define HP_ALGID     1
#define HP_HASHVAL   2
#define HP_HASHSIZE  4

typedef struct {
    DWORD    magic;
    DWORD    algid;
    uint64_t handle;
    DWORD    size;
    int      finished;
    BYTE     value[64];
} hash;

static hash *get_hash(HCRYPTHASH h)
{
    hash *p = (hash *)h;
    return p && p->magic == HASH_MAGIC ? p : NULL;
}

ADV BOOL CryptCreateHash(HCRYPTPROV h, DWORD algid, HCRYPTKEY key, DWORD flags, HCRYPTHASH *out)
{
    (void)flags;
    if (!get_prov(h)) { SetLastError(NTE_BAD_UID); return FALSE; }
    if (!out) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    if (key) { SetLastError(NTE_BAD_KEY); return FALSE; }
    DWORD alg, size;
    switch (algid) {
    case CALG_MD4:     alg = WB_HASH_MD4;    size = 16; break;
    case CALG_MD5:     alg = WB_HASH_MD5;    size = 16; break;
    case CALG_SHA1:    alg = WB_HASH_SHA1;   size = 20; break;
    case CALG_SHA_256: alg = WB_HASH_SHA256; size = 32; break;
    case CALG_SHA_384: alg = WB_HASH_SHA384; size = 48; break;
    case CALG_SHA_512: alg = WB_HASH_SHA512; size = 64; break;
    default: SetLastError(NTE_BAD_ALGID); return FALSE;
    }
    wb_crypto_hash q = { 0 };
    q.alg = alg;
    if (!NT_SUCCESS(host(WB_CRYPTO_HASH_NEW, &q))) { SetLastError(NTE_BAD_ALGID); return FALSE; }
    hash *p = alloc(sizeof *p);
    if (!p) { host(WB_CRYPTO_HASH_FREE, &q); SetLastError(ERROR_NOT_ENOUGH_MEMORY_); return FALSE; }
    memset(p, 0, sizeof *p);
    p->magic = HASH_MAGIC;
    p->algid = algid;
    p->handle = q.handle;
    p->size = size;
    *out = (HCRYPTHASH)p;
    return TRUE;
}

ADV BOOL CryptHashData(HCRYPTHASH h, const BYTE *data, DWORD len, DWORD flags)
{
    (void)flags;
    hash *p = get_hash(h);
    if (!p) { SetLastError(NTE_BAD_HASH); return FALSE; }
    if (p->finished) { SetLastError(NTE_BAD_HASH_STATE); return FALSE; }
    wb_crypto_hash q = { 0 };
    q.handle = p->handle;
    q.data = data;
    q.len = len;
    host(WB_CRYPTO_HASH_UPDATE, &q);
    return TRUE;
}

ADV BOOL CryptGetHashParam(HCRYPTHASH h, DWORD param, BYTE *data, DWORD *len, DWORD flags)
{
    (void)flags;
    hash *p = get_hash(h);
    if (!p) { SetLastError(NTE_BAD_HASH); return FALSE; }
    switch (param) {
    case HP_ALGID:    return put(data, len, &p->algid, 4);
    case HP_HASHSIZE: return put(data, len, &p->size, 4);
    case HP_HASHVAL:
        if (!data) return put(NULL, len, NULL, p->size);
        if (!p->finished) {
            if (!len || *len < p->size) return put(data, len, NULL, p->size);
            wb_crypto_hash q = { 0 };
            q.handle = p->handle;
            q.out = p->value;
            q.out_len = p->size;
            host(WB_CRYPTO_HASH_FINISH, &q);
            p->finished = 1;
        }
        return put(data, len, p->value, p->size);
    }
    SetLastError(NTE_BAD_TYPE);
    return FALSE;
}

ADV BOOL CryptSetHashParam(HCRYPTHASH h, DWORD param, const BYTE *data, DWORD flags)
{
    (void)flags;
    hash *p = get_hash(h);
    if (!p) { SetLastError(NTE_BAD_HASH); return FALSE; }
    if (param != HP_HASHVAL || !data) { SetLastError(NTE_BAD_TYPE); return FALSE; }
    memcpy(p->value, data, p->size);
    p->finished = 1;
    return TRUE;
}

ADV BOOL CryptDuplicateHash(HCRYPTHASH h, DWORD *reserved, DWORD flags, HCRYPTHASH *out)
{
    (void)reserved; (void)flags;
    hash *p = get_hash(h);
    if (!p || !out) { SetLastError(NTE_BAD_HASH); return FALSE; }
    wb_crypto_hash q = { 0 };
    q.handle = p->handle;
    if (!NT_SUCCESS(host(WB_CRYPTO_HASH_DUP, &q))) { SetLastError(NTE_BAD_HASH); return FALSE; }
    hash *d = alloc(sizeof *d);
    if (!d) { host(WB_CRYPTO_HASH_FREE, &q); SetLastError(ERROR_NOT_ENOUGH_MEMORY_); return FALSE; }
    *d = *p;
    d->handle = q.handle;
    *out = (HCRYPTHASH)d;
    return TRUE;
}

ADV BOOL CryptDestroyHash(HCRYPTHASH h)
{
    hash *p = get_hash(h);
    if (!p) { SetLastError(NTE_BAD_HASH); return FALSE; }
    wb_crypto_hash q = { 0 };
    q.handle = p->handle;
    host(WB_CRYPTO_HASH_FREE, &q);
    p->magic = 0;
    release(p);
    return TRUE;
}

/* keys: this provider holds none */
ADV BOOL CryptGetUserKey(HCRYPTPROV h, DWORD spec, HCRYPTKEY *out)
{
    (void)h; (void)spec;
    if (out) *out = 0;
    SetLastError(NTE_NO_KEY);
    return FALSE;
}

ADV BOOL CryptGenKey(HCRYPTPROV h, DWORD alg, DWORD flags, HCRYPTKEY *out)
{
    (void)h; (void)alg; (void)flags;
    if (out) *out = 0;
    SetLastError(NTE_BAD_ALGID);
    return FALSE;
}

ADV BOOL CryptDeriveKey(HCRYPTPROV h, DWORD alg, HCRYPTHASH base, DWORD flags, HCRYPTKEY *out)
{
    (void)h; (void)alg; (void)base; (void)flags;
    if (out) *out = 0;
    SetLastError(NTE_BAD_ALGID);
    return FALSE;
}

ADV BOOL CryptImportKey(HCRYPTPROV h, const BYTE *data, DWORD len, HCRYPTKEY pub, DWORD flags, HCRYPTKEY *out)
{
    (void)h; (void)data; (void)len; (void)pub; (void)flags;
    if (out) *out = 0;
    SetLastError(NTE_BAD_ALGID);
    return FALSE;
}

ADV BOOL CryptExportKey(HCRYPTKEY k, HCRYPTKEY exp, DWORD type, DWORD flags, BYTE *data, DWORD *len)
{
    (void)k; (void)exp; (void)type; (void)flags; (void)data; (void)len;
    SetLastError(NTE_BAD_KEY);
    return FALSE;
}

ADV BOOL CryptEncrypt(HCRYPTKEY k, HCRYPTHASH h, BOOL final, DWORD flags, BYTE *data, DWORD *len, DWORD cap)
{
    (void)k; (void)h; (void)final; (void)flags; (void)data; (void)len; (void)cap;
    SetLastError(NTE_BAD_KEY);
    return FALSE;
}

ADV BOOL CryptDecrypt(HCRYPTKEY k, HCRYPTHASH h, BOOL final, DWORD flags, BYTE *data, DWORD *len)
{
    (void)k; (void)h; (void)final; (void)flags; (void)data; (void)len;
    SetLastError(NTE_BAD_KEY);
    return FALSE;
}

ADV BOOL CryptDestroyKey(HCRYPTKEY k) { (void)k; return TRUE; }

/* ---------------- credentials ---------------- */
static void remember_array(void *arr, DWORD n);
typedef struct {
    LPWSTR Keyword;
    DWORD  Flags, ValueSize;
    BYTE  *Value;
} CREDENTIAL_ATTRIBUTEW;

typedef struct {
    DWORD     Flags, Type;
    LPWSTR    TargetName, Comment;
    FILETIME_ LastWritten;
    DWORD     CredentialBlobSize;
    BYTE     *CredentialBlob;
    DWORD     Persist, AttributeCount;
    CREDENTIAL_ATTRIBUTEW *Attributes;
    LPWSTR    TargetAlias, UserName;
} CREDENTIALW;

typedef struct { DWORD cbData; BYTE *pbData; } blob_t;
typedef BOOL (*protect_fn)(const blob_t *, const WCHAR *, const blob_t *, void *, void *, DWORD, blob_t *);
typedef BOOL (*unprotect_fn)(const blob_t *, WCHAR **, const blob_t *, void *, void *, DWORD, blob_t *);

#define CRED_TYPE_MAXIMUM 7
#define CRED_MAX_BLOB     2560
#define CRYPTPROTECT_UI_FORBIDDEN 1
#define HKEY_CURRENT_USER ((HKEY)(ULONG_PTR)0x80000001)
#define REG_BINARY 3

static protect_fn p_protect;
static unprotect_fn p_unprotect;

static int load_dpapi(void)
{
    if (__atomic_load_n(&p_unprotect, __ATOMIC_ACQUIRE)) return 1;
    HMODULE m = LoadLibraryW(u"crypt32.dll");
    if (!m) return 0;
    protect_fn pr = (protect_fn)(void *)GetProcAddress(m, "CryptProtectData");
    unprotect_fn un = (unprotect_fn)(void *)GetProcAddress(m, "CryptUnprotectData");
    if (!pr || !un) return 0;
    p_protect = pr;
    __atomic_store_n(&p_unprotect, un, __ATOMIC_RELEASE);
    return 1;
}

static HKEY cred_key(void)
{
    HKEY k;
    return RegCreateKeyExW(HKEY_CURRENT_USER, u"Software\\WinBridge\\Credentials", 0, NULL, 0, 0xF003F, NULL, &k, NULL) ? NULL : k;
}

static WCHAR *value_name(DWORD type, const WCHAR *target)
{
    size_t n = wcslen(target);
    WCHAR *v = alloc((n + 4) * 2);
    if (!v) return NULL;
    v[0] = (WCHAR)('0' + type);
    v[1] = ':';
    memcpy(v + 2, target, (n + 1) * 2);
    return v;
}

/* record: flags, persist, last written, blob length, blob, then comment,
 * user name and alias as (u32 chars incl. NUL, or 0 for NULL) + UTF-16 */
static void put_str(BYTE **w, const WCHAR *s)
{
    DWORD n = s ? (DWORD)wcslen(s) + 1 : 0;
    memcpy(*w, &n, 4);
    *w += 4;
    if (n) { memcpy(*w, s, n * 2); *w += n * 2; }
}

static size_t str_size(const WCHAR *s) { return 4 + (s ? (wcslen(s) + 1) * 2 : 0); }

ADV BOOL CredWriteW(const CREDENTIALW *c, DWORD flags)
{
    if (!c || !c->TargetName || !*c->TargetName || !c->Type || c->Type > CRED_TYPE_MAXIMUM
        || c->CredentialBlobSize > CRED_MAX_BLOB || (c->CredentialBlobSize && !c->CredentialBlob)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (flags & ~1u) { SetLastError(ERROR_INVALID_FLAGS); return FALSE; }
    if (c->Persist < 1 || c->Persist > 3) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    if (!load_dpapi()) { SetLastError(ERROR_NOT_FOUND); return FALSE; }
    size_t total = 4 + 4 + 8 + 4 + c->CredentialBlobSize + str_size(c->Comment) + str_size(c->UserName) + str_size(c->TargetAlias);
    BYTE *rec = alloc(total), *w = rec;
    if (!rec) { SetLastError(ERROR_NOT_ENOUGH_MEMORY_); return FALSE; }
    FILETIME_ now;
    GetSystemTimeAsFileTime(&now);
    memcpy(w, &c->Flags, 4); w += 4;
    memcpy(w, &c->Persist, 4); w += 4;
    memcpy(w, &now, 8); w += 8;
    memcpy(w, &c->CredentialBlobSize, 4); w += 4;
    if (c->CredentialBlobSize) memcpy(w, c->CredentialBlob, c->CredentialBlobSize);
    w += c->CredentialBlobSize;
    put_str(&w, c->Comment);
    put_str(&w, c->UserName);
    put_str(&w, c->TargetAlias);
    blob_t in = { (DWORD)total, rec }, out = { 0, NULL };
    BOOL ok = p_protect(&in, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out);
    memset(rec, 0, total);
    release(rec);
    if (!ok) return FALSE;
    HKEY k = cred_key();
    WCHAR *name = value_name(c->Type, c->TargetName);
    LSTATUS r = k && name ? RegSetValueExW(k, name, 0, REG_BINARY, out.pbData, out.cbData) : ERROR_NOT_FOUND;
    release(name);
    if (k) RegCloseKey(k);
    LocalFree(out.pbData);
    if (r) { SetLastError((DWORD)r); return FALSE; }
    return TRUE;
}

static int get_str(const BYTE **r, const BYTE *end, const WCHAR **s, DWORD *chars)
{
    DWORD n;
    if (end - *r < 4) return 0;
    memcpy(&n, *r, 4);
    *r += 4;
    if ((uint64_t)n * 2 > (uint64_t)(end - *r)) return 0;
    *s = n ? (const WCHAR *)*r : NULL;
    *chars = n;
    *r += (size_t)n * 2;
    return 1;
}

/* one allocation: the CREDENTIALW, the blob and the strings after it */
static CREDENTIALW *read_one(HKEY k, DWORD type, const WCHAR *name, const WCHAR *target)
{
    DWORD vt = 0, len = 0;
    if (RegQueryValueExW(k, name, NULL, &vt, NULL, &len) || vt != REG_BINARY || !len) return NULL;
    BYTE *sealed = alloc(len);
    if (!sealed) return NULL;
    CREDENTIALW *c = NULL;
    blob_t in = { len, sealed }, out = { 0, NULL };
    if (RegQueryValueExW(k, name, NULL, &vt, sealed, &len) || !p_unprotect(&in, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out))
        goto done;
    const BYTE *r = out.pbData, *end = out.pbData + out.cbData;
    DWORD cflags, persist, blen, nc, nu, na;
    FILETIME_ ft;
    const WCHAR *comment, *user, *alias;
    if (out.cbData < 20) goto done;
    memcpy(&cflags, r, 4);
    memcpy(&persist, r + 4, 4);
    memcpy(&ft, r + 8, 8);
    memcpy(&blen, r + 16, 4);
    r += 20;
    if (blen > (DWORD)(end - r)) goto done;
    const BYTE *bl = r;
    r += blen;
    if (!get_str(&r, end, &comment, &nc) || !get_str(&r, end, &user, &nu) || !get_str(&r, end, &alias, &na)) goto done;
    size_t nt = wcslen(target) + 1;
    size_t size = sizeof *c + blen + (nt + nc + nu + na) * 2 + 8;
    c = LocalAlloc(0x40, size);
    if (!c) goto done;
    BYTE *w = (BYTE *)(c + 1);
    c->Flags = cflags;
    c->Type = type;
    c->LastWritten = ft;
    c->Persist = persist;
    c->CredentialBlobSize = blen;
    if (blen) { c->CredentialBlob = w; memcpy(w, bl, blen); w += blen; }
    w += (uintptr_t)w & 1;
    c->TargetName = (WCHAR *)w; memcpy(w, target, nt * 2); w += nt * 2;
    if (comment) { c->Comment = (WCHAR *)w; memcpy(w, comment, nc * 2); w += nc * 2; }
    if (user)    { c->UserName = (WCHAR *)w; memcpy(w, user, nu * 2); w += nu * 2; }
    if (alias)   { c->TargetAlias = (WCHAR *)w; memcpy(w, alias, na * 2); }
done:
    if (out.pbData) { memset(out.pbData, 0, out.cbData); LocalFree(out.pbData); }
    release(sealed);
    return c;
}

ADV BOOL CredReadW(LPCWSTR target, DWORD type, DWORD flags, CREDENTIALW **out)
{
    if (!target || !out || !type || type > CRED_TYPE_MAXIMUM) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    if (flags) { SetLastError(ERROR_INVALID_FLAGS); return FALSE; }
    *out = NULL;
    if (!load_dpapi()) { SetLastError(ERROR_NOT_FOUND); return FALSE; }
    HKEY k = cred_key();
    WCHAR *name = value_name(type, target);
    CREDENTIALW *c = k && name ? read_one(k, type, name, target) : NULL;
    release(name);
    if (k) RegCloseKey(k);
    if (!c) { SetLastError(ERROR_NOT_FOUND); return FALSE; }
    *out = c;
    return TRUE;
}

ADV BOOL CredDeleteW(LPCWSTR target, DWORD type, DWORD flags)
{
    if (!target || !type || type > CRED_TYPE_MAXIMUM) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    if (flags) { SetLastError(ERROR_INVALID_FLAGS); return FALSE; }
    HKEY k = cred_key();
    WCHAR *name = value_name(type, target);
    LSTATUS r = k && name ? RegDeleteValueW(k, name) : ERROR_NOT_FOUND;
    release(name);
    if (k) RegCloseKey(k);
    if (r) { SetLastError(ERROR_NOT_FOUND); return FALSE; }
    return TRUE;
}

static int wild_match(const WCHAR *pat, const WCHAR *s)     /* "prefix*" or exact, case-insensitive */
{
    for (;; pat++, s++) {
        if (*pat == '*' && !pat[1]) return 1;
        WCHAR a = *pat >= 'a' && *pat <= 'z' ? *pat - 32 : *pat, b = *s >= 'a' && *s <= 'z' ? *s - 32 : *s;
        if (a != b) return 0;
        if (!a) return 1;
    }
}

ADV BOOL CredEnumerateW(LPCWSTR filter, DWORD flags, DWORD *count, CREDENTIALW ***out)
{
    if (!count || !out) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    *count = 0;
    *out = NULL;
    if (flags & ~1u) { SetLastError(ERROR_INVALID_FLAGS); return FALSE; }
    if (!load_dpapi()) { SetLastError(ERROR_NOT_FOUND); return FALSE; }
    HKEY k = cred_key();
    if (!k) { SetLastError(ERROR_NOT_FOUND); return FALSE; }
    CREDENTIALW *found[256];
    DWORD n = 0;
    WCHAR name[600];
    for (DWORD i = 0; n < 256; i++) {
        DWORD cch = 600;
        LSTATUS r = RegEnumValueW(k, i, name, &cch, NULL, NULL, NULL, NULL);
        if (r == ERROR_NO_MORE_ITEMS) break;
        if (r || cch < 3 || name[1] != ':' || name[0] < '1' || name[0] > '7') continue;
        if (filter && (flags & 1)) continue;                  /* CRED_ENUMERATE_ALL_CREDENTIALS wants no filter */
        if (filter && !wild_match(filter, name + 2)) continue;
        CREDENTIALW *c = read_one(k, (DWORD)(name[0] - '0'), name, name + 2);
        if (c) found[n++] = c;
    }
    RegCloseKey(k);
    if (!n) { SetLastError(ERROR_NOT_FOUND); return FALSE; }
    CREDENTIALW **arr = LocalAlloc(0x40, n * sizeof *arr);
    if (!arr) {
        for (DWORD i = 0; i < n; i++) LocalFree(found[i]);
        SetLastError(ERROR_NOT_ENOUGH_MEMORY_);
        return FALSE;
    }
    memcpy(arr, found, n * sizeof *arr);
    remember_array(arr, n);
    *count = n;
    *out = arr;
    return TRUE;
}

/* CredFree takes one CREDENTIALW or an array from CredEnumerate, whose
 * entries are blocks of their own: arrays are remembered here */
typedef struct cred_array { struct cred_array *next; CREDENTIALW **arr; DWORD n; } cred_array;
static cred_array *arrays;
static RTL_SRWLOCK arrays_lock;

static void remember_array(void *arr, DWORD n)
{
    cred_array *a = alloc(sizeof *a);
    if (!a) return;
    a->arr = arr;
    a->n = n;
    RtlAcquireSRWLockExclusive(&arrays_lock);
    a->next = arrays;
    arrays = a;
    RtlReleaseSRWLockExclusive(&arrays_lock);
}

ADV void CredFree(void *p)
{
    if (!p) return;
    cred_array *hit = NULL;
    RtlAcquireSRWLockExclusive(&arrays_lock);
    for (cred_array **pp = &arrays; *pp; pp = &(*pp)->next)
        if ((void *)(*pp)->arr == p) { hit = *pp; *pp = hit->next; break; }
    RtlReleaseSRWLockExclusive(&arrays_lock);
    if (hit) {
        for (DWORD i = 0; i < hit->n; i++) LocalFree(hit->arr[i]);
        release(hit);
    }
    LocalFree(p);
}

ADV BOOL CredGetSessionTypes(DWORD n, DWORD *types)
{
    for (DWORD i = 0; i < n; i++) types[i] = i && i <= CRED_TYPE_MAXIMUM ? 2 /* LOCAL_MACHINE */ : 0;
    return TRUE;
}

/* there are no CAPI keys (CryptGenKey/CryptImportKey fail), so nothing can sign */
ADV BOOL CryptSignHashW(HCRYPTHASH h, DWORD spec, LPCWSTR desc, DWORD flags, BYTE *sig, DWORD *len)
{
    (void)h; (void)spec; (void)desc; (void)flags; (void)sig;
    if (len) *len = 0;
    SetLastError(NTE_NO_KEY);
    return FALSE;
}

ADV BOOL CryptSignHashA(HCRYPTHASH h, DWORD spec, const char *desc, DWORD flags, BYTE *sig, DWORD *len)
{
    (void)desc;
    return CryptSignHashW(h, spec, NULL, flags, sig, len);
}

ADV BOOL CryptVerifySignatureW(HCRYPTHASH h, const BYTE *sig, DWORD len, HCRYPTKEY key, LPCWSTR desc, DWORD flags)
{
    (void)h; (void)sig; (void)len; (void)key; (void)desc; (void)flags;
    SetLastError(NTE_BAD_KEY);
    return FALSE;
}

ADV BOOL CryptVerifySignatureA(HCRYPTHASH h, const BYTE *sig, DWORD len, HCRYPTKEY key, const char *desc, DWORD flags)
{
    (void)desc;
    return CryptVerifySignatureW(h, sig, len, key, NULL, flags);
}
