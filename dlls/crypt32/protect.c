/* protect.c - DPAPI (CryptProtectData, CryptUnprotectData,
 * CryptProtectMemory) for the prefix (phase 8d).
 *
 * Windows ties DPAPI keys to the user's logon secret. Here the secret is a
 * random 256-bit key kept in the prefix's registry (HKCU for the user,
 * HKLM for CRYPTPROTECT_LOCAL_MACHINE), created on first use: data stays
 * unreadable outside the prefix, which is the boundary a prefix already
 * is. Blobs are WinBridge's own format, so blobs made on Windows do not
 * open here and the other way round.
 *
 * Blob: "WBDP" | version 1 | flags | salt[16] | description (UTF-16, with
 * NUL, length first) | data length | data XOR keystream | HMAC-SHA256.
 * Keys: HMAC-SHA256(master, "WBDP-enc"/"WBDP-mac" | salt | entropy); the
 * keystream is HMAC-SHA256(enc key, block counter). Encrypt-then-MAC, so
 * a wrong entropy or a modified blob fails with ERROR_INVALID_DATA.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "c32.h"

typedef void *HKEY;
IMPORT LONG RegCreateKeyExW(HKEY, LPCWSTR, DWORD, LPWSTR, DWORD, DWORD, void *, HKEY *, DWORD *);
IMPORT LONG RegQueryValueExW(HKEY, LPCWSTR, DWORD *, DWORD *, BYTE *, DWORD *);
IMPORT LONG RegSetValueExW(HKEY, LPCWSTR, DWORD, DWORD, const BYTE *, DWORD);
IMPORT LONG RegCloseKey(HKEY);

#define HKEY_CURRENT_USER  ((HKEY)(ULONG_PTR)0x80000001)
#define HKEY_LOCAL_MACHINE ((HKEY)(ULONG_PTR)0x80000002)
#define REG_BINARY 3
#define KEY_ALL_ACCESS 0xF003F

#define CRYPTPROTECT_LOCAL_MACHINE 0x4

static void random_bytes(void *p, DWORD n)
{
    wb_crypto_random r = { p, n };
    NtWbUnixCall(WB_UNIX_CRYPTO, WB_CRYPTO_RANDOM, &r);
}

/* the prefix's master key for the user or the machine */
static int master_key(int machine, BYTE key[32])
{
    static BYTE cache[2][32];
    static LONG have[2];
    if (__atomic_load_n(&have[machine], __ATOMIC_ACQUIRE)) { memcpy(key, cache[machine], 32); return 1; }
    HKEY k;
    if (RegCreateKeyExW(machine ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER, u"Software\\WinBridge\\Crypto", 0, NULL, 0,
                        KEY_ALL_ACCESS, NULL, &k, NULL)) return 0;
    DWORD type = 0, len = 32;
    LONG r = RegQueryValueExW(k, u"MasterKey", NULL, &type, key, &len);
    if (r || type != REG_BINARY || len != 32) {
        random_bytes(key, 32);
        RegSetValueExW(k, u"MasterKey", 0, REG_BINARY, key, 32);
        len = 32;                                            /* another process may have won: read back */
        if (RegQueryValueExW(k, u"MasterKey", NULL, &type, key, &len) || len != 32) { RegCloseKey(k); return 0; }
    }
    RegCloseKey(k);
    memcpy(cache[machine], key, 32);
    __atomic_store_n(&have[machine], 1, __ATOMIC_RELEASE);
    return 1;
}

typedef struct { const void *p; DWORD n; } part;

static int hmac(const BYTE *key, DWORD klen, const part *parts, int np, BYTE out[32])
{
    wb_crypto_hash h = { 0 };
    h.alg = WB_HASH_SHA256;
    h.hmac = 1;
    h.data = key;
    h.len = klen;
    if (!NT_SUCCESS(NtWbUnixCall(WB_UNIX_CRYPTO, WB_CRYPTO_HASH_NEW, &h))) return 0;
    for (int i = 0; i < np; i++) {
        h.data = parts[i].p;
        h.len = parts[i].n;
        NtWbUnixCall(WB_UNIX_CRYPTO, WB_CRYPTO_HASH_UPDATE, &h);
    }
    h.out = out;
    NTSTATUS st = NtWbUnixCall(WB_UNIX_CRYPTO, WB_CRYPTO_HASH_FINISH, &h);
    NtWbUnixCall(WB_UNIX_CRYPTO, WB_CRYPTO_HASH_FREE, &h);
    return NT_SUCCESS(st);
}

static void keystream_xor(const BYTE key[32], BYTE *p, DWORD n)
{
    BYTE ks[32];
    for (DWORD i = 0, block = 0; i < n; block++) {
        BYTE be[4] = { (BYTE)(block >> 24), (BYTE)(block >> 16), (BYTE)(block >> 8), (BYTE)block };
        part pt = { be, 4 };
        hmac(key, 32, &pt, 1, ks);
        for (DWORD j = 0; j < 32 && i < n; j++, i++) p[i] ^= ks[j];
    }
}

static int derive(int machine, const BYTE salt[16], const DATA_BLOB *entropy, BYTE kenc[32], BYTE kmac[32])
{
    BYTE m[32];
    if (!master_key(machine, m)) return 0;
    part e[3] = { { "WBDP-enc", 8 }, { salt, 16 }, { entropy ? entropy->pbData : NULL, entropy ? entropy->cbData : 0 } };
    int ok = hmac(m, 32, e, 3, kenc);
    e[0].p = "WBDP-mac";
    ok = ok && hmac(m, 32, e, 3, kmac);
    memset(m, 0, 32);
    return ok;
}

EXPORT BOOL CryptProtectData(const DATA_BLOB *in, const WCHAR *desc, const DATA_BLOB *entropy, void *reserved,
                             void *prompt, DWORD flags, DATA_BLOB *out)
{
    (void)reserved; (void)prompt;
    if (!in || !out) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    int machine = (flags & CRYPTPROTECT_LOCAL_MACHINE) != 0;
    DWORD dlen = desc ? (DWORD)(wcslen(desc) + 1) * 2 : 2;
    DWORD total = 4 + 4 + 4 + 16 + 4 + dlen + 4 + in->cbData + 32;
    BYTE *b = LocalAlloc(0, total);
    if (!b) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return FALSE; }
    BYTE *w = b;
    memcpy(w, "WBDP", 4); w += 4;
    DWORD v = 1; memcpy(w, &v, 4); w += 4;
    v = machine; memcpy(w, &v, 4); w += 4;
    BYTE *salt = w;
    random_bytes(salt, 16); w += 16;
    memcpy(w, &dlen, 4); w += 4;
    if (desc) memcpy(w, desc, dlen); else w[0] = w[1] = 0;
    w += dlen;
    memcpy(w, &in->cbData, 4); w += 4;
    memcpy(w, in->pbData, in->cbData);
    BYTE kenc[32], kmac[32];
    if (!derive(machine, salt, entropy, kenc, kmac)) { LocalFree(b); SetLastError(NTE_BAD_DATA); return FALSE; }
    keystream_xor(kenc, w, in->cbData);
    w += in->cbData;
    part all = { b, (DWORD)(w - b) };
    hmac(kmac, 32, &all, 1, w);
    memset(kenc, 0, 32);
    memset(kmac, 0, 32);
    out->pbData = b;
    out->cbData = total;
    return TRUE;
}

EXPORT BOOL CryptUnprotectData(const DATA_BLOB *in, WCHAR **desc, const DATA_BLOB *entropy, void *reserved,
                               void *prompt, DWORD flags, DATA_BLOB *out)
{
    (void)reserved; (void)prompt; (void)flags;
    if (desc) *desc = NULL;
    if (!in || !out || !in->pbData) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    const BYTE *b = in->pbData;
    DWORD n = in->cbData, v, machine, dlen, clen;
    if (n < 36 + 2 + 4 + 32 || memcmp(b, "WBDP", 4)) goto bad;
    memcpy(&v, b + 4, 4);
    memcpy(&machine, b + 8, 4);
    memcpy(&dlen, b + 28, 4);
    if (v != 1 || machine > 1 || dlen < 2 || dlen > n - 68) goto bad;
    memcpy(&clen, b + 32 + dlen, 4);
    if ((uint64_t)32 + dlen + 4 + clen + 32 != n) goto bad;
    BYTE kenc[32], kmac[32], mac[32];
    if (!derive((int)machine, b + 12, entropy, kenc, kmac)) goto bad;
    part all = { b, n - 32 };
    hmac(kmac, 32, &all, 1, mac);
    BYTE diff = 0;
    for (int i = 0; i < 32; i++) diff |= mac[i] ^ b[n - 32 + i];
    if (diff) goto bad;
    BYTE *data = LocalAlloc(0, clen ? clen : 1);
    if (!data) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return FALSE; }
    memcpy(data, b + 36 + dlen, clen);
    keystream_xor(kenc, data, clen);
    memset(kenc, 0, 32);
    memset(kmac, 0, 32);
    if (desc) {
        *desc = LocalAlloc(0, dlen);
        if (*desc) { memcpy(*desc, b + 32, dlen); (*desc)[dlen / 2 - 1] = 0; }
    }
    out->pbData = data;
    out->cbData = clen;
    return TRUE;
bad:
    SetLastError(ERROR_INVALID_DATA);
    return FALSE;
}

/* CryptProtectMemory: in place, blocks of 16 bytes. SAME_PROCESS (0) uses
 * a key made for this process; CROSS_PROCESS (1) and SAME_LOGON (2) the
 * user's master key. The transform is its own inverse. */
static BOOL memory_xor(void *p, DWORD n, DWORD flags)
{
    if (n % 16 || flags > 2) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    static BYTE proc_key[32];
    static LONG have;
    BYTE key[32];
    if (flags == 0) {
        if (!__atomic_load_n(&have, __ATOMIC_ACQUIRE)) {
            BYTE k[32];
            random_bytes(k, 32);
            LONG z = 0;
            if (__atomic_compare_exchange_n(&have, &z, 2, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                memcpy(proc_key, k, 32);
                __atomic_store_n(&have, 1, __ATOMIC_RELEASE);
            }
            while (__atomic_load_n(&have, __ATOMIC_ACQUIRE) != 1) NtYieldExecution();
        }
        memcpy(key, proc_key, 32);
    } else if (!master_key(0, key)) { SetLastError(NTE_BAD_DATA); return FALSE; }
    BYTE derived[32];
    part pt = { "WBDP-mem", 8 };
    hmac(key, 32, &pt, 1, derived);
    keystream_xor(derived, p, n);
    memset(key, 0, 32);
    memset(derived, 0, 32);
    return TRUE;
}

EXPORT BOOL CryptProtectMemory(void *p, DWORD n, DWORD flags) { return memory_xor(p, n, flags); }
EXPORT BOOL CryptUnprotectMemory(void *p, DWORD n, DWORD flags) { return memory_xor(p, n, flags); }
