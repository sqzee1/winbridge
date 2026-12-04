/* chain.c - certificate chains, message and object queries (phase 10).
 * Chromium verifies TLS servers with its own verifier and root store, so
 * these are only reached for client certificates and Authenticode checks:
 * no chain is ever built and no object is recognized.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "c32.h"

IMPORT void SetLastError(DWORD);

#define CRYPT_E_NOT_FOUND     0x80092004
#define CRYPT_E_NO_MATCH      0x80092009
#define NTE_BAD_KEYSET        0x80090016
#ifndef E_INVALIDARG
#define E_INVALIDARG          0x80070057
#endif

BOOL CertGetCertificateChain(HANDLE engine, const void *cert, void *time, HANDLE store, void *para,
                             DWORD flags, void *reserved, const void **chain)
{
    (void)engine; (void)cert; (void)time; (void)store; (void)para; (void)flags; (void)reserved;
    if (chain) *chain = NULL;
    SetLastError(CRYPT_E_NOT_FOUND);
    return FALSE;
}

void CertFreeCertificateChain(const void *chain) { (void)chain; }

const void *CertFindChainInStore(HANDLE store, DWORD enc, DWORD flags, DWORD type, const void *para,
                                 const void *prev)
{
    (void)store; (void)enc; (void)flags; (void)type; (void)para; (void)prev;
    SetLastError(CRYPT_E_NOT_FOUND);
    return NULL;
}

BOOL CryptAcquireCertificatePrivateKey(const void *cert, DWORD flags, void *para, ULONG_PTR *key,
                                       DWORD *spec, BOOL *free_key)
{
    (void)cert; (void)flags; (void)para;
    if (key) *key = 0;
    if (spec) *spec = 0;
    if (free_key) *free_key = FALSE;
    SetLastError(NTE_BAD_KEYSET);
    return FALSE;
}

BOOL CryptMsgClose(HANDLE msg) { (void)msg; return TRUE; }

BOOL CryptMsgGetParam(HANDLE msg, DWORD type, DWORD index, void *data, DWORD *len)
{
    (void)msg; (void)type; (void)index; (void)data;
    if (len) *len = 0;
    SetLastError(E_INVALIDARG);
    return FALSE;
}

BOOL CryptQueryObject(DWORD type, const void *obj, DWORD content, DWORD format, DWORD flags, DWORD *enc,
                      DWORD *content_type, DWORD *format_type, HANDLE *store, HANDLE *msg, const void **ctx)
{
    (void)type; (void)obj; (void)content; (void)format; (void)flags; (void)enc; (void)content_type;
    (void)format_type;
    if (store) *store = NULL;
    if (msg) *msg = NULL;
    if (ctx) *ctx = NULL;
    SetLastError(CRYPT_E_NO_MATCH);
    return FALSE;
}

BOOL CryptVerifyCertificateSignatureEx(ULONG_PTR prov, DWORD enc, DWORD subject_type, void *subject,
                                       DWORD issuer_type, void *issuer, DWORD flags, void *extra)
{
    (void)prov; (void)enc; (void)subject_type; (void)subject; (void)issuer_type; (void)issuer; (void)flags;
    (void)extra;
    SetLastError(E_INVALIDARG);
    return FALSE;
}

/* Rust's rustls-platform-verifier (Roblox Studio's StudioMCP.exe) makes an
 * engine before each chain: it exists, but no chain is built in it, so
 * HTTPS through that verifier fails cleanly. */
static int chain_engine_dummy;

BOOL CertCreateCertificateChainEngine(const void *config, HANDLE *engine)
{
    if (!config || !engine) { SetLastError(E_INVALIDARG); return FALSE; }
    *engine = (HANDLE)&chain_engine_dummy;
    return TRUE;
}

void CertFreeCertificateChainEngine(HANDLE engine) { (void)engine; }

BOOL CertVerifyCertificateChainPolicy(const char *policy, const void *chain, const void *para, void *status)
{
    (void)policy; (void)para;
    if (!chain || !status) { SetLastError(E_INVALIDARG); return FALSE; }
    ((DWORD *)status)[1] = CRYPT_E_NOT_FOUND;          /* CERT_CHAIN_POLICY_STATUS.dwError */
    return TRUE;
}
