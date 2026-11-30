/* secur32.c - SSPI with the Schannel package (phase 8d).
 *
 * TLS runs in the host's OpenSSL (src/wbcore/crypto.c); this file keeps
 * the Schannel contract: tokens in and out of InitializeSecurityContext /
 * AcceptSecurityContext, SEC_E_INCOMPLETE_MESSAGE with a MISSING count,
 * SECBUFFER_EXTRA for bytes past the end of the handshake, in-place
 * EncryptMessage/DecryptMessage on STREAM_HEADER | DATA | STREAM_TRAILER.
 *
 * Input is cut into whole TLS records here and fed one at a time, so the
 * host never holds bytes the caller will hand over again.
 *
 * Protocols: TLS 1.0 to 1.2, as Windows 10 19045 enables by default; a
 * request for TLS 1.3 alone gets 1.2. A client checks the server's chain
 * against the host's trusted roots and the target name, unless the
 * credentials ask for manual validation. Server and client certificates
 * come from crypt32 contexts that carry a private key (PFXImportCertStore).
 *
 * Not here: Negotiate/NTLM/Kerberos, ALPN, renegotiation, session reuse
 * across contexts, SSL 2/3.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "wb/minidll.h"
#include "wb/cryptinfo.h"

typedef LONG SECURITY_STATUS;
typedef struct { ULONG_PTR dwLower, dwUpper; } SecHandle;
typedef struct { ULONG cbBuffer, BufferType; void *pvBuffer; } SecBuffer;
typedef struct { ULONG ulVersion, cBuffers; SecBuffer *pBuffers; } SecBufferDesc;
typedef struct { ULONG fCapabilities; USHORT wVersion, wRPCID; ULONG cbMaxToken; WCHAR *Name, *Comment; } SecPkgInfoW;
typedef struct { ULONG fCapabilities; USHORT wVersion, wRPCID; ULONG cbMaxToken; char *Name, *Comment; } SecPkgInfoA;

typedef struct {
    DWORD  dwCertEncodingType;
    BYTE  *pbCertEncoded;
    DWORD  cbCertEncoded;
    void  *pCertInfo;
    void  *hCertStore;
} CERT_CONTEXT;

typedef struct {
    DWORD dwVersion, cCreds;
    const CERT_CONTEXT **paCred;
    void *hRootStore;
    DWORD cMappers;
    void **aphMappers;
    DWORD cSupportedAlgs;
    DWORD *palgSupportedAlgs;
    DWORD grbitEnabledProtocols, dwMinimumCipherStrength, dwMaximumCipherStrength, dwSessionLifespan, dwFlags, dwCredFormat;
} SCHANNEL_CRED;

typedef struct {
    DWORD cAlpnIds;
    void *rgstrAlpnIds;
    DWORD grbitDisabledProtocols;
    DWORD cDisabledCrypto;
    void *pDisabledCrypto;
    DWORD dwFlags;
} TLS_PARAMETERS;

typedef struct {
    DWORD dwVersion, dwCredFormat, cCreds;
    const CERT_CONTEXT **paCred;
    void *hRootStore;
    DWORD cMappers;
    void **aphMappers;
    DWORD dwSessionLifespan, dwFlags, cTlsParameters;
    TLS_PARAMETERS *pTlsParameters;
} SCH_CREDENTIALS;

#define SEC_E_OK                     ((SECURITY_STATUS)0)
#define SEC_E_INSUFFICIENT_MEMORY    ((SECURITY_STATUS)0x80090300)
#define SEC_E_INVALID_HANDLE         ((SECURITY_STATUS)0x80090301)
#define SEC_E_UNSUPPORTED_FUNCTION   ((SECURITY_STATUS)0x80090302)
#define SEC_E_INTERNAL_ERROR         ((SECURITY_STATUS)0x80090304)
#define SEC_E_SECPKG_NOT_FOUND       ((SECURITY_STATUS)0x80090305)
#define SEC_E_INVALID_TOKEN          ((SECURITY_STATUS)0x80090308)
#define SEC_E_UNKNOWN_CREDENTIALS    ((SECURITY_STATUS)0x8009030D)
#define SEC_E_NO_CREDENTIALS         ((SECURITY_STATUS)0x8009030E)
#define SEC_E_INCOMPLETE_MESSAGE     ((SECURITY_STATUS)0x80090318)
#define SEC_E_BUFFER_TOO_SMALL       ((SECURITY_STATUS)0x80090321)
#define SEC_E_WRONG_PRINCIPAL        ((SECURITY_STATUS)0x80090322)
#define SEC_E_UNTRUSTED_ROOT         ((SECURITY_STATUS)0x80090325)
#define SEC_E_ILLEGAL_MESSAGE        ((SECURITY_STATUS)0x80090326)
#define SEC_E_CERT_UNKNOWN           ((SECURITY_STATUS)0x80090327)
#define SEC_E_CERT_EXPIRED           ((SECURITY_STATUS)0x80090328)
#define SEC_E_DECRYPT_FAILURE        ((SECURITY_STATUS)0x80090330)
#define SEC_E_ALGORITHM_MISMATCH     ((SECURITY_STATUS)0x80090331)
#define SEC_E_INVALID_PARAMETER      ((SECURITY_STATUS)0x8009035D)
#define SEC_I_CONTINUE_NEEDED        ((SECURITY_STATUS)0x00090312)
#define SEC_I_CONTEXT_EXPIRED        ((SECURITY_STATUS)0x00090317)

#define SECBUFFER_EMPTY          0
#define SECBUFFER_DATA           1
#define SECBUFFER_TOKEN          2
#define SECBUFFER_MISSING        4
#define SECBUFFER_EXTRA          5
#define SECBUFFER_STREAM_TRAILER 6
#define SECBUFFER_STREAM_HEADER  7
#define SECBUFFER_ALERT          17
#define SECBUFFER_ATTRMASK       0xF0000000

#define SECPKG_CRED_INBOUND  1
#define SECPKG_CRED_OUTBOUND 2

#define ISC_REQ_ALLOCATE_MEMORY        0x00000100
#define ISC_REQ_MANUAL_CRED_VALIDATION 0x00080000
#define ASC_REQ_MUTUAL_AUTH            0x00000002
#define ASC_REQ_ALLOCATE_MEMORY        0x00000100

#define SCH_CRED_NO_SERVERNAME_CHECK    0x00000004
#define SCH_CRED_MANUAL_CRED_VALIDATION 0x00000008

#define SCHANNEL_CRED_VERSION   4
#define SCH_CREDENTIALS_VERSION 5

#define SP_PROT_TLS1_0 0x000000C0
#define SP_PROT_TLS1_1 0x00000300
#define SP_PROT_TLS1_2 0x00000C00
#define SP_PROT_TLS1_3 0x00003000

#define SECPKG_ATTR_SIZES               0
#define SECPKG_ATTR_STREAM_SIZES        4
#define SECPKG_ATTR_PACKAGE_INFO        10
#define SECPKG_ATTR_APPLICATION_PROTOCOL 35
#define SECPKG_ATTR_REMOTE_CERT_CONTEXT 0x53
#define SECPKG_ATTR_LOCAL_CERT_CONTEXT  0x54
#define SECPKG_ATTR_CONNECTION_INFO     0x5a
#define SECPKG_ATTR_CIPHER_INFO         0x64
#define SECPKG_ATTR_SESSION_INFO        0x5d

#define WB_PRIVATE_KEY_PROP_ID 0xFFF0       /* crypt32's: the PKCS#8 key of a PFX import */

IMPORT BOOL CertGetCertificateContextProperty(const CERT_CONTEXT *, DWORD, void *, DWORD *);
IMPORT const CERT_CONTEXT *CertDuplicateCertificateContext(const CERT_CONTEXT *);
IMPORT BOOL CertFreeCertificateContext(const CERT_CONTEXT *);
IMPORT void *CertOpenStore(const char *, DWORD, ULONG_PTR, DWORD, const void *);
IMPORT BOOL CertCloseStore(void *, DWORD);
IMPORT BOOL CertAddEncodedCertificateToStore(void *, DWORD, const BYTE *, DWORD, DWORD, const CERT_CONTEXT **);

static NTSTATUS host(ULONG f, void *p) { return NtWbUnixCall(WB_UNIX_CRYPTO, f, p); }

/* ---- packages ---- */
static const WCHAR unisp_w[] = u"Microsoft Unified Security Protocol Provider";
static const WCHAR schannel_w[] = u"Schannel";
static const WCHAR default_tls_w[] = u"Default TLS SSP";

static int wcsieq(const WCHAR *a, const WCHAR *b)
{
    for (;; a++, b++) {
        WCHAR x = *a >= 'a' && *a <= 'z' ? *a - 32 : *a, y = *b >= 'a' && *b <= 'z' ? *b - 32 : *b;
        if (x != y) return 0;
        if (!x) return 1;
    }
}

static int is_schannel(const WCHAR *name)
{
    return name && (wcsieq(name, unisp_w) || wcsieq(name, schannel_w) || wcsieq(name, default_tls_w));
}

static WCHAR *a_to_w(const char *s)
{
    if (!s) return NULL;
    int n = MultiByteToWideChar(0, 0, s, -1, NULL, 0);
    WCHAR *w = n > 0 ? heap_alloc((SIZE_T)n * 2) : NULL;
    if (w) MultiByteToWideChar(0, 0, s, -1, w, n);
    return w;
}

/* 0x107B3 = INTEGRITY|PRIVACY|CONNECTION|MULTI_REQUIRED|EXTENDED_ERROR|IMPERSONATION|ACCEPT_WIN32_NAME|STREAM|MUTUAL_AUTH */
#define SCHANNEL_CAPS 0x000107B3
#define SCHANNEL_MAX_TOKEN 0x6000

EXPORT SECURITY_STATUS QuerySecurityPackageInfoW(const WCHAR *name, SecPkgInfoW **out)
{
    if (!out) return SEC_E_INVALID_PARAMETER;
    *out = NULL;
    if (!is_schannel(name)) return SEC_E_SECPKG_NOT_FOUND;
    DWORD nl = (DWORD)sizeof unisp_w, cl = (DWORD)sizeof(u"Schannel Security Package");
    SecPkgInfoW *p = heap_zalloc(sizeof *p + nl + cl);
    if (!p) return SEC_E_INSUFFICIENT_MEMORY;
    p->fCapabilities = SCHANNEL_CAPS;
    p->wVersion = 1;
    p->wRPCID = 14;                                         /* UNISP_RPC_ID */
    p->cbMaxToken = SCHANNEL_MAX_TOKEN;
    p->Name = (WCHAR *)(p + 1);
    memcpy(p->Name, unisp_w, nl);
    p->Comment = (WCHAR *)((BYTE *)p->Name + nl);
    memcpy(p->Comment, u"Schannel Security Package", cl);
    *out = p;
    return SEC_E_OK;
}

EXPORT SECURITY_STATUS QuerySecurityPackageInfoA(const char *name, SecPkgInfoA **out)
{
    if (!out) return SEC_E_INVALID_PARAMETER;
    *out = NULL;
    WCHAR *w = a_to_w(name);
    int ok = is_schannel(w);
    heap_free(w);
    if (!ok) return SEC_E_SECPKG_NOT_FOUND;
    static const char n[] = "Microsoft Unified Security Protocol Provider", c[] = "Schannel Security Package";
    SecPkgInfoA *p = heap_zalloc(sizeof *p + sizeof n + sizeof c);
    if (!p) return SEC_E_INSUFFICIENT_MEMORY;
    p->fCapabilities = SCHANNEL_CAPS;
    p->wVersion = 1;
    p->wRPCID = 14;
    p->cbMaxToken = SCHANNEL_MAX_TOKEN;
    p->Name = (char *)(p + 1);
    memcpy(p->Name, n, sizeof n);
    p->Comment = p->Name + sizeof n;
    memcpy(p->Comment, c, sizeof c);
    *out = p;
    return SEC_E_OK;
}

EXPORT SECURITY_STATUS EnumerateSecurityPackagesW(ULONG *count, SecPkgInfoW **out)
{
    if (!count || !out) return SEC_E_INVALID_PARAMETER;
    *count = 1;
    return QuerySecurityPackageInfoW(unisp_w, out);
}

EXPORT SECURITY_STATUS EnumerateSecurityPackagesA(ULONG *count, SecPkgInfoA **out)
{
    if (!count || !out) return SEC_E_INVALID_PARAMETER;
    *count = 1;
    return QuerySecurityPackageInfoA("Microsoft Unified Security Protocol Provider", out);
}

EXPORT SECURITY_STATUS FreeContextBuffer(void *p)
{
    heap_free(p);
    return SEC_E_OK;
}

/* ---- credentials ---- */
enum { CRED_MAGIC = 0x43524544, CTX_MAGIC = 0x53435458 };

typedef struct {
    DWORD magic;
    DWORD use;               /* INBOUND / OUTBOUND */
    DWORD flags;             /* SCH_CRED_* */
    DWORD min_ver, max_ver;
    const CERT_CONTEXT *cert;
    BYTE *key;
    DWORD key_len;
} cred;

static void protocols(DWORD enabled, DWORD disabled, DWORD *lo, DWORD *hi)
{
    static const struct { DWORD bits, ver; } map[] = {
        { SP_PROT_TLS1_0, 0x0301 }, { SP_PROT_TLS1_1, 0x0302 }, { SP_PROT_TLS1_2, 0x0303 } };
    if (!enabled) enabled = SP_PROT_TLS1_0 | SP_PROT_TLS1_1 | SP_PROT_TLS1_2;
    enabled &= ~disabled;
    if ((enabled & SP_PROT_TLS1_3) && !(enabled & SP_PROT_TLS1_2)) enabled |= SP_PROT_TLS1_2;
    *lo = *hi = 0;
    for (unsigned i = 0; i < 3; i++)
        if (enabled & map[i].bits) { if (!*lo) *lo = map[i].ver; *hi = map[i].ver; }
}

static void cred_free(cred *c)
{
    if (c->cert) CertFreeCertificateContext(c->cert);
    if (c->key) { memset(c->key, 0, c->key_len); heap_free(c->key); }
    c->magic = 0;
    heap_free(c);
}

EXPORT SECURITY_STATUS AcquireCredentialsHandleW(const WCHAR *principal, const WCHAR *package, ULONG use, void *logon,
                                                 void *auth, void *getkey, void *getkeyarg, SecHandle *out, LARGE_INTEGER *expiry)
{
    (void)principal; (void)logon; (void)getkey; (void)getkeyarg;
    if (!out) return SEC_E_INVALID_PARAMETER;
    if (!is_schannel(package)) return SEC_E_SECPKG_NOT_FOUND;
    if (use != SECPKG_CRED_INBOUND && use != SECPKG_CRED_OUTBOUND) return SEC_E_UNKNOWN_CREDENTIALS;
    cred *c = heap_zalloc(sizeof *c);
    if (!c) return SEC_E_INSUFFICIENT_MEMORY;
    c->magic = CRED_MAGIC;
    c->use = use;
    const CERT_CONTEXT *cert = NULL;
    DWORD enabled = 0, disabled = 0;
    if (auth) {
        DWORD ver = *(DWORD *)auth;
        if (ver == SCHANNEL_CRED_VERSION) {
            SCHANNEL_CRED *sc = auth;
            if (sc->cCreds) cert = sc->paCred[0];
            enabled = sc->grbitEnabledProtocols;
            c->flags = sc->dwFlags;
        } else if (ver == SCH_CREDENTIALS_VERSION) {
            SCH_CREDENTIALS *sc = auth;
            if (sc->cCreds) cert = sc->paCred[0];
            c->flags = sc->dwFlags;
            for (DWORD i = 0; i < sc->cTlsParameters; i++) disabled |= sc->pTlsParameters[i].grbitDisabledProtocols;
        } else {
            heap_free(c);
            return SEC_E_UNKNOWN_CREDENTIALS;
        }
    }
    protocols(enabled, disabled, &c->min_ver, &c->max_ver);
    if (!c->max_ver) { heap_free(c); return SEC_E_ALGORITHM_MISMATCH; }
    if (cert) {
        DWORD len = 0;
        if (!CertGetCertificateContextProperty(cert, WB_PRIVATE_KEY_PROP_ID, NULL, &len) || !len
            || !(c->key = heap_alloc(len)) || !CertGetCertificateContextProperty(cert, WB_PRIVATE_KEY_PROP_ID, c->key, &len)) {
            heap_free(c->key);
            heap_free(c);
            return SEC_E_NO_CREDENTIALS;
        }
        c->key_len = len;
        c->cert = CertDuplicateCertificateContext(cert);
    } else if (use == SECPKG_CRED_INBOUND) {
        heap_free(c);
        return SEC_E_NO_CREDENTIALS;
    }
    out->dwLower = (ULONG_PTR)c;
    out->dwUpper = CRED_MAGIC;
    if (expiry) expiry->QuadPart = 0x7FFFFFFFFFFFFFFFLL;
    return SEC_E_OK;
}

EXPORT SECURITY_STATUS AcquireCredentialsHandleA(const char *principal, const char *package, ULONG use, void *logon,
                                                 void *auth, void *getkey, void *getkeyarg, SecHandle *out, LARGE_INTEGER *expiry)
{
    (void)principal;
    WCHAR *p = a_to_w(package);
    SECURITY_STATUS r = AcquireCredentialsHandleW(NULL, p, use, logon, auth, getkey, getkeyarg, out, expiry);
    heap_free(p);
    return r;
}

static cred *get_cred(const SecHandle *h)
{
    if (!h || h->dwUpper != CRED_MAGIC) return NULL;
    cred *c = (cred *)h->dwLower;
    return c && c->magic == CRED_MAGIC ? c : NULL;
}

EXPORT SECURITY_STATUS FreeCredentialsHandle(SecHandle *h)
{
    cred *c = get_cred(h);
    if (!c) return SEC_E_INVALID_HANDLE;
    cred_free(c);
    h->dwLower = h->dwUpper = 0;
    return SEC_E_OK;
}

EXPORT SECURITY_STATUS QueryCredentialsAttributesW(SecHandle *h, ULONG attr, void *buf)
{
    (void)attr; (void)buf;
    return get_cred(h) ? SEC_E_UNSUPPORTED_FUNCTION : SEC_E_INVALID_HANDLE;
}

EXPORT SECURITY_STATUS QueryCredentialsAttributesA(SecHandle *h, ULONG attr, void *buf)
{
    return QueryCredentialsAttributesW(h, attr, buf);
}

/* ---- contexts ---- */
typedef struct {
    DWORD    magic;
    uint64_t tls;
    int      server;
    int      done;
    int      shutdown;
    int      closed;
    DWORD    attrs;
    const CERT_CONTEXT *local;
    BYTE    *scratch;        /* one record, encrypted or plain */
    wb_crypto_tls_info info;
} context;

#define SCRATCH_SIZE (16384 + 2048)

static BYTE *scratch(context *c)
{
    if (!c->scratch) c->scratch = heap_alloc(SCRATCH_SIZE);
    return c->scratch;
}

static context *get_ctx(const SecHandle *h)
{
    if (!h || h->dwUpper != CTX_MAGIC) return NULL;
    context *c = (context *)h->dwLower;
    return c && c->magic == CTX_MAGIC ? c : NULL;
}

static SECURITY_STATUS tls_error(DWORD e)
{
    switch (e) {
    case WB_TLS_ERR_UNTRUSTED: return SEC_E_UNTRUSTED_ROOT;
    case WB_TLS_ERR_EXPIRED:   return SEC_E_CERT_EXPIRED;
    case WB_TLS_ERR_NAME:      return SEC_E_WRONG_PRINCIPAL;
    case WB_TLS_ERR_BAD_CERT:  return SEC_E_CERT_UNKNOWN;
    case WB_TLS_ERR_NO_CREDS:  return SEC_E_NO_CREDENTIALS;
    case WB_TLS_ERR_ALGORITHM: return SEC_E_ALGORITHM_MISMATCH;
    case WB_TLS_ERR_PROTOCOL:  return SEC_E_ILLEGAL_MESSAGE;
    default:                   return SEC_E_INTERNAL_ERROR;
    }
}

static SecBuffer *find_buf(SecBufferDesc *d, ULONG type)
{
    if (!d) return NULL;
    for (ULONG i = 0; i < d->cBuffers; i++)
        if ((d->pBuffers[i].BufferType & ~SECBUFFER_ATTRMASK) == type) return &d->pBuffers[i];
    return NULL;
}

/* everything the host has to send, into the output token */
static SECURITY_STATUS drain(context *c, SecBufferDesc *out, int alloc)
{
    SecBuffer *tok = find_buf(out, SECBUFFER_TOKEN);
    wb_crypto_tls_io io = { 0 };
    io.handle = c->tls;
    host(WB_CRYPTO_TLS_DRAIN, &io);                         /* how much is pending */
    DWORD pending = io.more;
    if (!tok) return pending ? SEC_E_INVALID_TOKEN : SEC_E_OK;
    if (!pending) { tok->cbBuffer = 0; if (alloc) tok->pvBuffer = NULL; return SEC_E_OK; }
    BYTE *dst;
    if (alloc) {
        if (!(dst = heap_alloc(pending))) return SEC_E_INSUFFICIENT_MEMORY;
    } else {
        if (!tok->pvBuffer || tok->cbBuffer < pending) return SEC_E_BUFFER_TOO_SMALL;
        dst = tok->pvBuffer;
    }
    io.out = dst;
    io.out_cap = pending;
    host(WB_CRYPTO_TLS_DRAIN, &io);
    tok->pvBuffer = dst;
    tok->cbBuffer = io.out_len;
    return SEC_E_OK;
}

static DWORD record_len(const BYTE *p, DWORD n)        /* 0: incomplete header */
{
    return n < 5 ? 0 : 5 + ((DWORD)p[3] << 8 | p[4]);
}

/* the handshake half shared by ISC and ASC */
static SECURITY_STATUS step(context *c, SecBufferDesc *in, SecBufferDesc *out, int alloc)
{
    SecBuffer *tok = find_buf(in, SECBUFFER_TOKEN);
    const BYTE *p = tok && tok->pvBuffer ? tok->pvBuffer : NULL;
    DWORD n = p ? tok->cbBuffer : 0, used = 0;
    int fed = 0;
    wb_crypto_tls_io io = { 0 };
    io.handle = c->tls;
    if (!p) {                                               /* the opening call: nothing to read */
        host(WB_CRYPTO_TLS_HANDSHAKE, &io);
    }
    while (p && used < n) {
        DWORD rl = record_len(p + used, n - used);
        if (!rl || rl > n - used) break;
        if (p[used] < 20 || p[used] > 24) return SEC_E_ILLEGAL_MESSAGE;   /* not a TLS record */
        io.in = p + used;
        io.in_len = rl;
        host(WB_CRYPTO_TLS_FEED, &io);
        used += rl;
        fed = 1;
        host(WB_CRYPTO_TLS_HANDSHAKE, &io);
        if (io.state != WB_TLS_CONTINUE) break;
    }
    if (p && !fed) {
        SecBuffer *miss = find_buf(in, SECBUFFER_EMPTY);
        if (miss) {
            DWORD rl = record_len(p, n);
            miss->BufferType = SECBUFFER_MISSING;
            miss->cbBuffer = rl ? rl - n : 5 - n;
        }
        return SEC_E_INCOMPLETE_MESSAGE;
    }
    SECURITY_STATUS st = drain(c, out, alloc);
    if (st != SEC_E_OK) return st;
    if (io.state == WB_TLS_FAIL) return tls_error(io.error);
    if (used < n) {
        SecBuffer *extra = find_buf(in, SECBUFFER_EMPTY);
        if (extra) { extra->BufferType = SECBUFFER_EXTRA; extra->cbBuffer = n - used; }
    }
    if (io.state == WB_TLS_DONE) {
        c->done = 1;
        c->info.handle = c->tls;
        host(WB_CRYPTO_TLS_INFO, &c->info);
        return SEC_E_OK;
    }
    return SEC_I_CONTINUE_NEEDED;
}

static SECURITY_STATUS close_token(context *c, SecBufferDesc *out, int alloc)
{
    wb_crypto_tls_io io = { 0 };
    io.handle = c->tls;
    host(WB_CRYPTO_TLS_SHUTDOWN, &io);
    c->shutdown = 0;
    c->closed = 1;
    return drain(c, out, alloc);
}

static SECURITY_STATUS start(cred *cr, int server, const WCHAR *target, DWORD req, context **out)
{
    context *c = heap_zalloc(sizeof *c);
    if (!c) return SEC_E_INSUFFICIENT_MEMORY;
    c->magic = CTX_MAGIC;
    c->server = server;
    wb_crypto_tls_new n = { 0 };
    n.flags = server ? WB_TLS_SERVER : 0;
    if (server && (req & ASC_REQ_MUTUAL_AUTH)) n.flags |= WB_TLS_REQUEST_CLIENT;
    if (!server && ((cr->flags & SCH_CRED_MANUAL_CRED_VALIDATION) || (req & ISC_REQ_MANUAL_CRED_VALIDATION))) n.flags |= WB_TLS_NO_VERIFY;
    if (!server && (cr->flags & SCH_CRED_NO_SERVERNAME_CHECK)) n.flags |= WB_TLS_NO_NAME_CHECK;
    n.min_version = cr->min_ver;
    n.max_version = cr->max_ver;
    char name[256];
    if (target && !server) {
        int k = WideCharToMultiByte(65001, 0, target, -1, name, sizeof name, NULL, NULL);
        if (k > 0) n.server_name = name;
    }
    if (cr->cert) {
        n.cert = cr->cert->pbCertEncoded;
        n.cert_len = cr->cert->cbCertEncoded;
        n.key = cr->key;
        n.key_len = cr->key_len;
        c->local = CertDuplicateCertificateContext(cr->cert);
    }
    NTSTATUS st = host(WB_CRYPTO_TLS_NEW, &n);
    if (!NT_SUCCESS(st)) {
        if (c->local) CertFreeCertificateContext(c->local);
        heap_free(c);
        return st == STATUS_NOT_SUPPORTED ? SEC_E_INTERNAL_ERROR : tls_error(n.error);
    }
    c->tls = n.handle;
    *out = c;
    return SEC_E_OK;
}

#define RET_FLAGS 0x0001C01C       /* REPLAY|SEQUENCE|CONFIDENTIALITY|EXTENDED_ERROR|STREAM */

EXPORT SECURITY_STATUS InitializeSecurityContextW(SecHandle *hcred, SecHandle *hctx, const WCHAR *target, ULONG req,
                                                  ULONG reserved1, ULONG rep, SecBufferDesc *in, ULONG reserved2,
                                                  SecHandle *newctx, SecBufferDesc *out, ULONG *attrs, LARGE_INTEGER *expiry)
{
    (void)reserved1; (void)rep; (void)reserved2;
    int alloc = (req & ISC_REQ_ALLOCATE_MEMORY) != 0;
    context *c = hctx ? get_ctx(hctx) : NULL;
    if (hctx && !c) return SEC_E_INVALID_HANDLE;
    if (!c) {
        cred *cr = get_cred(hcred);
        if (!cr) return SEC_E_INVALID_HANDLE;
        if (cr->use != SECPKG_CRED_OUTBOUND) return SEC_E_UNKNOWN_CREDENTIALS;
        if (!newctx) return SEC_E_INVALID_PARAMETER;
        SECURITY_STATUS st = start(cr, 0, target, req, &c);
        if (st != SEC_E_OK) return st;
        newctx->dwLower = (ULONG_PTR)c;
        newctx->dwUpper = CTX_MAGIC;
        in = NULL;                                          /* ALPN lists and the like: not used */
    } else if (newctx && newctx != hctx) *newctx = *hctx;
    if (attrs) *attrs = (req & RET_FLAGS) | (alloc ? ISC_REQ_ALLOCATE_MEMORY : 0);
    if (expiry) expiry->QuadPart = 0x7FFFFFFFFFFFFFFFLL;
    if (c->shutdown) return close_token(c, out, alloc);
    if (c->done) {
        SecBuffer *tok = find_buf(out, SECBUFFER_TOKEN);
        if (tok) tok->cbBuffer = 0;
        return SEC_E_OK;
    }
    return step(c, in, out, alloc);
}

EXPORT SECURITY_STATUS InitializeSecurityContextA(SecHandle *hcred, SecHandle *hctx, const char *target, ULONG req,
                                                  ULONG reserved1, ULONG rep, SecBufferDesc *in, ULONG reserved2,
                                                  SecHandle *newctx, SecBufferDesc *out, ULONG *attrs, LARGE_INTEGER *expiry)
{
    WCHAR *w = a_to_w(target);
    SECURITY_STATUS r = InitializeSecurityContextW(hcred, hctx, w, req, reserved1, rep, in, reserved2, newctx, out, attrs, expiry);
    heap_free(w);
    return r;
}

EXPORT SECURITY_STATUS AcceptSecurityContext(SecHandle *hcred, SecHandle *hctx, SecBufferDesc *in, ULONG req, ULONG rep,
                                             SecHandle *newctx, SecBufferDesc *out, ULONG *attrs, LARGE_INTEGER *expiry)
{
    (void)rep;
    int alloc = (req & ASC_REQ_ALLOCATE_MEMORY) != 0;
    context *c = hctx ? get_ctx(hctx) : NULL;
    if (hctx && !c) return SEC_E_INVALID_HANDLE;
    if (!c) {
        cred *cr = get_cred(hcred);
        if (!cr) return SEC_E_INVALID_HANDLE;
        if (cr->use != SECPKG_CRED_INBOUND) return SEC_E_UNKNOWN_CREDENTIALS;
        if (!newctx) return SEC_E_INVALID_PARAMETER;
        SecBuffer *tok = find_buf(in, SECBUFFER_TOKEN);
        if (!tok || !tok->pvBuffer || !tok->cbBuffer) return SEC_E_INVALID_TOKEN;
        DWORD rl = record_len(tok->pvBuffer, tok->cbBuffer);
        if (!rl || rl > tok->cbBuffer) {                    /* not even one record: no context yet */
            SecBuffer *miss = find_buf(in, SECBUFFER_EMPTY);
            if (miss) { miss->BufferType = SECBUFFER_MISSING; miss->cbBuffer = rl ? rl - tok->cbBuffer : 5 - tok->cbBuffer; }
            return SEC_E_INCOMPLETE_MESSAGE;
        }
        SECURITY_STATUS st = start(cr, 1, NULL, req, &c);
        if (st != SEC_E_OK) return st;
        newctx->dwLower = (ULONG_PTR)c;
        newctx->dwUpper = CTX_MAGIC;
    } else if (newctx && newctx != hctx) *newctx = *hctx;
    if (attrs) *attrs = (req & 0x0001801C) | (alloc ? ASC_REQ_ALLOCATE_MEMORY : 0);
    if (expiry) expiry->QuadPart = 0x7FFFFFFFFFFFFFFFLL;
    if (c->shutdown) return close_token(c, out, alloc);
    if (c->done) return SEC_E_OK;
    return step(c, in, out, alloc);
}

EXPORT SECURITY_STATUS DeleteSecurityContext(SecHandle *h)
{
    context *c = get_ctx(h);
    if (!c) return SEC_E_INVALID_HANDLE;
    wb_crypto_tls_io io = { 0 };
    io.handle = c->tls;
    host(WB_CRYPTO_TLS_FREE, &io);
    if (c->local) CertFreeCertificateContext(c->local);
    heap_free(c->scratch);
    c->magic = 0;
    heap_free(c);
    h->dwLower = h->dwUpper = 0;
    return SEC_E_OK;
}

EXPORT SECURITY_STATUS ApplyControlToken(SecHandle *h, SecBufferDesc *in)
{
    context *c = get_ctx(h);
    if (!c) return SEC_E_INVALID_HANDLE;
    SecBuffer *tok = find_buf(in, SECBUFFER_TOKEN);
    if (!tok || tok->cbBuffer < 4) return SEC_E_INVALID_TOKEN;
    DWORD what;
    memcpy(&what, tok->pvBuffer, 4);
    if (what != 1) return SEC_E_UNSUPPORTED_FUNCTION;      /* SCHANNEL_SHUTDOWN */
    c->shutdown = 1;
    return SEC_E_OK;
}

EXPORT SECURITY_STATUS CompleteAuthToken(SecHandle *h, SecBufferDesc *t) { (void)h; (void)t; return SEC_E_UNSUPPORTED_FUNCTION; }
EXPORT SECURITY_STATUS ImpersonateSecurityContext(SecHandle *h) { (void)h; return SEC_E_UNSUPPORTED_FUNCTION; }
EXPORT SECURITY_STATUS RevertSecurityContext(SecHandle *h) { (void)h; return SEC_E_UNSUPPORTED_FUNCTION; }
EXPORT SECURITY_STATUS MakeSignature(SecHandle *h, ULONG q, SecBufferDesc *m, ULONG s) { (void)h; (void)q; (void)m; (void)s; return SEC_E_UNSUPPORTED_FUNCTION; }
EXPORT SECURITY_STATUS VerifySignature(SecHandle *h, SecBufferDesc *m, ULONG s, ULONG *q) { (void)h; (void)m; (void)s; (void)q; return SEC_E_UNSUPPORTED_FUNCTION; }
EXPORT SECURITY_STATUS QuerySecurityContextToken(SecHandle *h, void **t) { (void)h; (void)t; return SEC_E_UNSUPPORTED_FUNCTION; }
EXPORT SECURITY_STATUS SetContextAttributesW(SecHandle *h, ULONG a, void *b, ULONG n) { (void)h; (void)a; (void)b; (void)n; return SEC_E_UNSUPPORTED_FUNCTION; }
EXPORT SECURITY_STATUS SetContextAttributesA(SecHandle *h, ULONG a, void *b, ULONG n) { (void)h; (void)a; (void)b; (void)n; return SEC_E_UNSUPPORTED_FUNCTION; }

/* ---- stream sizes and messages ---- */
static void stream_sizes(context *c, ULONG *hdr, ULONG *trl)
{
    *hdr = 5 + c->info.explicit_iv;
    *trl = c->info.aead ? c->info.mac_len : c->info.mac_len + c->info.block;
}

EXPORT SECURITY_STATUS EncryptMessage(SecHandle *h, ULONG qop, SecBufferDesc *msg, ULONG seq)
{
    (void)qop; (void)seq;
    context *c = get_ctx(h);
    if (!c) return SEC_E_INVALID_HANDLE;
    if (!c->done) return SEC_E_INVALID_HANDLE;
    SecBuffer *hb = find_buf(msg, SECBUFFER_STREAM_HEADER), *db = find_buf(msg, SECBUFFER_DATA),
              *tb = find_buf(msg, SECBUFFER_STREAM_TRAILER);
    if (!hb || !db || !tb) return SEC_E_INVALID_TOKEN;
    ULONG hdr, trl;
    stream_sizes(c, &hdr, &trl);
    if (db->cbBuffer > 16384) return SEC_E_INVALID_PARAMETER;
    if (hb->cbBuffer < hdr) return SEC_E_BUFFER_TOO_SMALL;
    wb_crypto_tls_io io = { 0 };
    io.handle = c->tls;
    io.in = db->pvBuffer;
    io.in_len = db->cbBuffer;
    if (!NT_SUCCESS(host(WB_CRYPTO_TLS_WRITE, &io))) return SEC_E_INTERNAL_ERROR;
    BYTE *rec = scratch(c);
    if (!rec) return SEC_E_INSUFFICIENT_MEMORY;
    io.out = rec;
    io.out_cap = SCRATCH_SIZE;
    host(WB_CRYPTO_TLS_DRAIN, &io);
    DWORD total = io.out_len;
    if (io.more || total < hdr + db->cbBuffer || total - hdr - db->cbBuffer > tb->cbBuffer) return SEC_E_INTERNAL_ERROR;
    memcpy(hb->pvBuffer, rec, hdr);
    hb->cbBuffer = hdr;
    memcpy(db->pvBuffer, rec + hdr, db->cbBuffer);
    tb->cbBuffer = total - hdr - db->cbBuffer;
    memcpy(tb->pvBuffer, rec + hdr + db->cbBuffer, tb->cbBuffer);
    return SEC_E_OK;
}

EXPORT SECURITY_STATUS DecryptMessage(SecHandle *h, SecBufferDesc *msg, ULONG seq, ULONG *qop)
{
    (void)seq;
    if (qop) *qop = 0;
    context *c = get_ctx(h);
    if (!c) return SEC_E_INVALID_HANDLE;
    if (!msg || msg->cBuffers < 4) return SEC_E_INVALID_TOKEN;
    SecBuffer *db = find_buf(msg, SECBUFFER_DATA);
    if (!db || !db->pvBuffer) return SEC_E_INVALID_TOKEN;
    BYTE *p = db->pvBuffer;
    DWORD n = db->cbBuffer, rl = record_len(p, n);
    SecBuffer *b = msg->pBuffers;
    if (!rl || rl > n) {
        for (ULONG i = 0; i < msg->cBuffers; i++)
            if (&b[i] != db && b[i].BufferType == SECBUFFER_EMPTY) {
                b[i].BufferType = SECBUFFER_MISSING;
                b[i].cbBuffer = rl ? rl - n : 5 - n;
                break;
            }
        return SEC_E_INCOMPLETE_MESSAGE;
    }
    if (p[0] < 20 || p[0] > 24) return SEC_E_ILLEGAL_MESSAGE;
    wb_crypto_tls_io io = { 0 };
    io.handle = c->tls;
    io.in = p;
    io.in_len = rl;
    host(WB_CRYPTO_TLS_FEED, &io);
    BYTE *plain = scratch(c);
    if (!plain) return SEC_E_INSUFFICIENT_MEMORY;
    io.out = plain;
    io.out_cap = SCRATCH_SIZE;
    host(WB_CRYPTO_TLS_READ, &io);
    if (io.state == WB_TLS_FAIL) return SEC_E_DECRYPT_FAILURE;
    ULONG hdr, trl;
    stream_sizes(c, &hdr, &trl);
    if (hdr > rl) hdr = 5;
    DWORD plen = io.state == WB_TLS_DONE ? io.out_len : 0;
    if (plen > rl - hdr) return SEC_E_DECRYPT_FAILURE;
    memcpy(p + hdr, plain, plen);
    /* lay the buffers out as Schannel does: header, data, trailer, extra */
    SecBuffer out[4] = {
        { hdr, SECBUFFER_STREAM_HEADER, p },
        { plen, SECBUFFER_DATA, p + hdr },
        { rl - hdr - plen, SECBUFFER_STREAM_TRAILER, p + hdr + plen },
        { n - rl, n > rl ? SECBUFFER_EXTRA : SECBUFFER_EMPTY, n > rl ? p + rl : NULL },
    };
    for (int i = 0; i < 4; i++) b[i] = out[i];
    if (n == rl) b[3].cbBuffer = 0;
    if (io.state == WB_TLS_CLOSED) { c->closed = 1; return SEC_I_CONTEXT_EXPIRED; }
    return SEC_E_OK;
}

/* ---- attributes ---- */
typedef struct { ULONG cbHeader, cbTrailer, cbMaximumMessage, cBuffers, cbBlockSize; } stream_sizes_t;
typedef struct { ULONG cbMaxToken, cbMaxSignature, cbBlockSize, cbSecurityTrailer; } sizes_t;
typedef struct { DWORD dwProtocol, aiCipher, dwCipherStrength, aiHash, dwHashStrength, aiExch, dwExchStrength; } conn_info_t;
typedef struct {
    DWORD dwVersion, dwProtocol, dwCipherSuite, dwBaseCipherSuite;
    WCHAR szCipherSuite[64], szCipher[64];
    DWORD dwCipherLen, dwCipherBlockLen;
    WCHAR szHash[64];
    DWORD dwHashLen;
    WCHAR szExchange[64];
    DWORD dwMinExchangeLen, dwMaxExchangeLen;
    WCHAR szCertificate[64];
    DWORD dwKeyType;
} cipher_info_t;

static DWORD proto_bits(const context *c)
{
    DWORD v = c->info.version, bit = v == 0x0301 ? 0x40 : v == 0x0302 ? 0x100 : v == 0x0304 ? 0x1000 : 0x400;
    return c->server ? bit : bit << 1;
}

static void wcopy(WCHAR *d, const char *s) { while ((*d++ = (WCHAR)(BYTE)*s++)) ; }

static SECURITY_STATUS query(context *c, ULONG attr, void *buf, int wide)
{
    (void)wide;
    if (!buf) return SEC_E_INVALID_PARAMETER;
    switch (attr) {
    case SECPKG_ATTR_STREAM_SIZES: {
        if (!c->done) return SEC_E_INVALID_HANDLE;
        stream_sizes_t *s = buf;
        stream_sizes(c, &s->cbHeader, &s->cbTrailer);
        s->cbMaximumMessage = 16384;
        s->cBuffers = 4;
        s->cbBlockSize = c->info.aead ? 1 : c->info.block;
        return SEC_E_OK;
    }
    case SECPKG_ATTR_SIZES: {
        sizes_t *s = buf;
        s->cbMaxToken = SCHANNEL_MAX_TOKEN;
        s->cbMaxSignature = 0;
        s->cbBlockSize = c->info.aead ? 1 : c->info.block;
        s->cbSecurityTrailer = 0;
        return SEC_E_OK;
    }
    case SECPKG_ATTR_CONNECTION_INFO: {
        if (!c->done) return SEC_E_INVALID_HANDLE;
        conn_info_t *ci = buf;
        int aes = c->info.cipher_bits == 128 || c->info.cipher_bits == 256;
        ci->dwProtocol = proto_bits(c);
        ci->aiCipher = aes ? (c->info.cipher_bits == 128 ? 0x660E : 0x6610) : c->info.block == 8 ? 0x6603 : 0;
        ci->dwCipherStrength = c->info.cipher_bits;
        ci->aiHash = c->info.hash == WB_HASH_SHA384 ? 0x800D : c->info.hash == WB_HASH_SHA256 ? 0x800C : 0x8004;
        ci->dwHashStrength = c->info.hash == WB_HASH_SHA384 ? 384 : c->info.hash == WB_HASH_SHA256 ? 256 : 160;
        ci->aiExch = c->info.kx == 2 ? 0xAE06 : c->info.kx == 3 ? 0xAA02 : 0xA400;
        ci->dwExchStrength = c->info.kx == 2 ? 256 : 2048;
        return SEC_E_OK;
    }
    case SECPKG_ATTR_CIPHER_INFO: {
        if (!c->done) return SEC_E_INVALID_HANDLE;
        cipher_info_t *ci = buf;
        memset(ci, 0, sizeof *ci);
        ci->dwVersion = 1;
        ci->dwProtocol = c->info.version;
        ci->dwCipherSuite = ci->dwBaseCipherSuite = c->info.cipher_id;
        ci->dwCipherLen = c->info.cipher_bits;
        ci->dwCipherBlockLen = c->info.aead ? 1 : c->info.block;
        wcopy(ci->szCipher, c->info.aead ? (c->info.explicit_iv ? "AES" : "CHACHA20_POLY1305") : "AES");
        wcopy(ci->szHash, c->info.hash == WB_HASH_SHA384 ? "SHA384" : c->info.hash == WB_HASH_SHA256 ? "SHA256" : "SHA1");
        ci->dwHashLen = c->info.hash == WB_HASH_SHA384 ? 384 : c->info.hash == WB_HASH_SHA256 ? 256 : 160;
        wcopy(ci->szExchange, c->info.kx == 2 ? "ECDHE" : c->info.kx == 3 ? "DH" : "RSA");
        wcopy(ci->szCertificate, c->info.sig == 2 ? "ECDSA" : "RSA");
        return SEC_E_OK;
    }
    case SECPKG_ATTR_REMOTE_CERT_CONTEXT: {
        wb_crypto_tls_io io = { 0 };
        io.handle = c->tls;
        host(WB_CRYPTO_TLS_PEER_CERT, &io);
        if (!io.more) return SEC_E_NO_CREDENTIALS;
        BYTE *der = heap_alloc(io.more);
        if (!der) return SEC_E_INSUFFICIENT_MEMORY;
        io.out = der;
        io.out_cap = io.more;
        host(WB_CRYPTO_TLS_PEER_CERT, &io);
        void *store = CertOpenStore((const char *)2 /* MEMORY */, 0, 0, 0, NULL);
        const CERT_CONTEXT *cc = NULL;
        if (store) {
            CertAddEncodedCertificateToStore(store, 1, der, io.out_len, 4 /* ALWAYS */, &cc);
            CertCloseStore(store, 0);
        }
        heap_free(der);
        if (!cc) return SEC_E_INTERNAL_ERROR;
        *(const CERT_CONTEXT **)buf = cc;
        return SEC_E_OK;
    }
    case SECPKG_ATTR_LOCAL_CERT_CONTEXT:
        if (!c->local) return SEC_E_NO_CREDENTIALS;
        *(const CERT_CONTEXT **)buf = CertDuplicateCertificateContext(c->local);
        return SEC_E_OK;
    case SECPKG_ATTR_APPLICATION_PROTOCOL:
        memset(buf, 0, 4 + 4 + 1 + 255);                    /* SecApplicationProtocolNegotiationStatus_None */
        return SEC_E_OK;
    case SECPKG_ATTR_SESSION_INFO:
        memset(buf, 0, 8 + 32);                             /* dwFlags, cbSessionId, rgbSessionId[32] */
        return SEC_E_OK;
    case SECPKG_ATTR_PACKAGE_INFO:
        return wide ? QuerySecurityPackageInfoW(unisp_w, buf) : QuerySecurityPackageInfoA("Schannel", buf);
    }
    return SEC_E_UNSUPPORTED_FUNCTION;
}

EXPORT SECURITY_STATUS QueryContextAttributesW(SecHandle *h, ULONG attr, void *buf)
{
    context *c = get_ctx(h);
    return c ? query(c, attr, buf, 1) : SEC_E_INVALID_HANDLE;
}

EXPORT SECURITY_STATUS QueryContextAttributesA(SecHandle *h, ULONG attr, void *buf)
{
    context *c = get_ctx(h);
    return c ? query(c, attr, buf, 0) : SEC_E_INVALID_HANDLE;
}

EXPORT SECURITY_STATUS QueryContextAttributesExW(SecHandle *h, ULONG attr, void *buf, ULONG size)
{
    (void)size;
    return QueryContextAttributesW(h, attr, buf);
}

/* ---- the dispatch tables ---- */
typedef struct {
    ULONG dwVersion;
    void *EnumerateSecurityPackages, *QueryCredentialsAttributes, *AcquireCredentialsHandle, *FreeCredentialsHandle,
         *Reserved2, *InitializeSecurityContext, *AcceptSecurityContext, *CompleteAuthToken, *DeleteSecurityContext,
         *ApplyControlToken, *QueryContextAttributes, *ImpersonateSecurityContext, *RevertSecurityContext,
         *MakeSignature, *VerifySignature, *FreeContextBuffer, *QuerySecurityPackageInfo, *Reserved3, *Reserved4,
         *ExportSecurityContext, *ImportSecurityContext, *AddCredentials, *Reserved8, *QuerySecurityContextToken,
         *EncryptMessage, *DecryptMessage, *SetContextAttributes, *SetCredentialsAttributes, *ChangeAccountPassword,
         *QueryContextAttributesEx, *QueryCredentialsAttributesEx;
} function_table;

static function_table table_w = {
    4, EnumerateSecurityPackagesW, QueryCredentialsAttributesW, AcquireCredentialsHandleW, FreeCredentialsHandle,
    NULL, InitializeSecurityContextW, AcceptSecurityContext, CompleteAuthToken, DeleteSecurityContext,
    ApplyControlToken, QueryContextAttributesW, ImpersonateSecurityContext, RevertSecurityContext,
    MakeSignature, VerifySignature, FreeContextBuffer, QuerySecurityPackageInfoW, NULL, NULL,
    NULL, NULL, NULL, NULL, QuerySecurityContextToken,
    EncryptMessage, DecryptMessage, SetContextAttributesW, NULL, NULL, QueryContextAttributesExW, NULL,
};

static function_table table_a = {
    4, EnumerateSecurityPackagesA, QueryCredentialsAttributesA, AcquireCredentialsHandleA, FreeCredentialsHandle,
    NULL, InitializeSecurityContextA, AcceptSecurityContext, CompleteAuthToken, DeleteSecurityContext,
    ApplyControlToken, QueryContextAttributesA, ImpersonateSecurityContext, RevertSecurityContext,
    MakeSignature, VerifySignature, FreeContextBuffer, QuerySecurityPackageInfoA, NULL, NULL,
    NULL, NULL, NULL, NULL, QuerySecurityContextToken,
    EncryptMessage, DecryptMessage, SetContextAttributesA, NULL, NULL, NULL, NULL,
};

EXPORT function_table *InitSecurityInterfaceW(void) { return &table_w; }
EXPORT function_table *InitSecurityInterfaceA(void) { return &table_a; }
