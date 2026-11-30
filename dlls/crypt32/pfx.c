/* pfx.c - PKCS#12 import (phase 8d). The host's libcrypto opens the PFX;
 * the certificates land in a memory store and the private key stays on
 * the certificate that owns it, as a WinBridge property next to a
 * CERT_KEY_PROV_INFO naming a container. secur32 reads it from there for
 * Schannel server and client credentials. Nothing is persisted, whatever
 * the flags ask.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "c32.h"

EXPORT BOOL PFXIsPFXBlob(const CRYPT_DATA_BLOB *pfx)
{
    if (!pfx || !pfx->pbData) return FALSE;
    der in = { pfx->pbData, pfx->cbData };
    der_el seq, ver;
    if (!der_expect(&in, 0x30, &seq)) return FALSE;
    der s = seq.val;
    return der_expect(&s, 0x02, &ver) && ver.val.n == 1 && ver.val.p[0] == 3;
}

static char *utf8(const WCHAR *w)
{
    if (!w) return NULL;
    int n = WideCharToMultiByte(65001, 0, w, -1, NULL, 0, NULL, NULL);
    char *a = n > 0 ? heap_alloc((SIZE_T)n) : NULL;
    if (a) WideCharToMultiByte(65001, 0, w, -1, a, n, NULL, NULL);
    return a;
}

static NTSTATUS open_pfx(const CRYPT_DATA_BLOB *pfx, const WCHAR *password, wb_crypto_pkcs12 *p)
{
    memset(p, 0, sizeof *p);
    p->pfx = pfx->pbData;
    p->pfx_len = pfx->cbData;
    char *pw = utf8(password);
    p->password = pw;
    p->out_cap = pfx->cbData * 2 + 4096;
    NTSTATUS st;
    for (int tries = 0; tries < 3; tries++) {
        p->out = heap_alloc(p->out_cap);
        if (!p->out) { st = STATUS_NO_MEMORY; break; }
        st = NtWbUnixCall(WB_UNIX_CRYPTO, WB_CRYPTO_PKCS12, p);
        if (st != STATUS_BUFFER_TOO_SMALL) break;
        heap_free(p->out);
        p->out = NULL;
        p->out_cap = p->out_len + 16;
    }
    heap_free(pw);
    p->password = NULL;
    return st;
}

EXPORT BOOL PFXVerifyPassword(const CRYPT_DATA_BLOB *pfx, const WCHAR *password, DWORD flags)
{
    (void)flags;
    if (!PFXIsPFXBlob(pfx)) return FALSE;
    wb_crypto_pkcs12 p;
    NTSTATUS st = open_pfx(pfx, password, &p);
    heap_free(p.out);
    return NT_SUCCESS(st) && p.result == 0;
}

EXPORT void *PFXImportCertStore(const CRYPT_DATA_BLOB *pfx, const WCHAR *password, DWORD flags)
{
    (void)flags;
    if (!pfx || !pfx->pbData) { SetLastError(ERROR_INVALID_PARAMETER); return NULL; }
    if (!PFXIsPFXBlob(pfx)) { SetLastError(CRYPT_E_ASN1_BADTAG); return NULL; }
    wb_crypto_pkcs12 p;
    NTSTATUS st = open_pfx(pfx, password, &p);
    if (!NT_SUCCESS(st) || p.result) {
        heap_free(p.out);
        SetLastError(NT_SUCCESS(st) && p.result == 1 ? ERROR_INVALID_PASSWORD : NTE_BAD_DATA);
        return NULL;
    }
    store *s = store_new(0);
    if (!s) { heap_free(p.out); SetLastError(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
    BYTE *r = p.out;
    for (DWORD i = 0; i < p.cert_count; i++) {
        DWORD len;
        memcpy(&len, r, 4);
        r += 4;
        int added;
        c_ctx *c = ctx_add(s, r, len, 4 /* ALWAYS */, &added);
        if (c && i == 0 && p.key_len) {
            BYTE id[20];
            WCHAR name[48] = u"WinBridge-PFX-";
            static const char hx[] = "0123456789abcdef";
            int k = 14;
            random_bytes_(id, 16);
            for (int j = 0; j < 16; j++) { name[k++] = (WCHAR)hx[id[j] >> 4]; name[k++] = (WCHAR)hx[id[j] & 15]; }
            name[k] = 0;
            CRYPT_KEY_PROV_INFO kp = { name, (WCHAR *)u"Microsoft Enhanced Cryptographic Provider v1.0", 1 /* PROV_RSA_FULL */,
                                       0, 0, NULL, 1 /* AT_KEYEXCHANGE */ };
            CertSetCertificateContextProperty(&c->pub, CERT_KEY_PROV_INFO_PROP_ID, 0, &kp);
            prop_set(c, WB_PRIVATE_KEY_PROP_ID, p.out + p.out_len - p.key_len, p.key_len);
        }
        if (c) ctx_release(c);
        r += len;
    }
    memset(p.out, 0, p.out_len);
    heap_free(p.out);
    return s;
}
