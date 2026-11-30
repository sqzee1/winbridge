/* crypto.c - NtWbUnixCall(WB_UNIX_CRYPTO): randomness, hashes, PKCS#12
 * and TLS for bcrypt, advapi32, crypt32 and secur32 (phase 8d).
 *
 * Randomness is getrandom(). Everything else uses the host's OpenSSL 3
 * (libcrypto.so.3, libssl.so.3), loaded with dlopen on first use and
 * declared here by hand: no OpenSSL headers are needed to build and a host
 * without the libraries only loses these calls.
 *
 * TLS. Schannel hands tokens back and forth, so each context is one SSL
 * object between two memory BIOs: what the peer sent is FED into rbio,
 * the handshake or SSL_read/SSL_write run, and whatever SSL wants to send
 * is DRAINED from wbio. secur32 cuts the input into whole records before
 * feeding, so the Schannel rules about incomplete messages and extra data
 * stay on its side.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define _GNU_SOURCE
#include "wbcore.h"
#include "wb/cryptinfo.h"

#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>

/* ---- the OpenSSL entry points used here ---- */
typedef struct ossl ossl;   /* every OpenSSL object is opaque here */

#define OSSL_FUNCS(X) \
    X(c, ossl *, EVP_get_digestbyname, (const char *)) \
    X(c, ossl *, EVP_MD_CTX_new, (void)) \
    X(c, void, EVP_MD_CTX_free, (ossl *)) \
    X(c, int, EVP_MD_CTX_copy_ex, (ossl *, const ossl *)) \
    X(c, int, EVP_DigestInit_ex, (ossl *, const ossl *, ossl *)) \
    X(c, int, EVP_DigestUpdate, (ossl *, const void *, size_t)) \
    X(c, int, EVP_DigestFinal_ex, (ossl *, unsigned char *, unsigned *)) \
    X(c, ossl *, HMAC_CTX_new, (void)) \
    X(c, void, HMAC_CTX_free, (ossl *)) \
    X(c, int, HMAC_CTX_copy, (ossl *, ossl *)) \
    X(c, int, HMAC_Init_ex, (ossl *, const void *, int, const ossl *, ossl *)) \
    X(c, int, HMAC_Update, (ossl *, const unsigned char *, size_t)) \
    X(c, int, HMAC_Final, (ossl *, unsigned char *, unsigned *)) \
    X(c, ossl *, d2i_PKCS12, (ossl **, const unsigned char **, long)) \
    X(c, int, PKCS12_verify_mac, (ossl *, const char *, int)) \
    X(c, int, PKCS12_parse, (ossl *, const char *, ossl **, ossl **, ossl **)) \
    X(c, void, PKCS12_free, (ossl *)) \
    X(c, ossl *, d2i_X509, (ossl **, const unsigned char **, long)) \
    X(c, int, i2d_X509, (ossl *, unsigned char **)) \
    X(c, void, X509_free, (ossl *)) \
    X(c, ossl *, d2i_AutoPrivateKey, (ossl **, const unsigned char **, long)) \
    X(c, ossl *, EVP_PKEY2PKCS8, (const ossl *)) \
    X(c, int, i2d_PKCS8_PRIV_KEY_INFO, (ossl *, unsigned char **)) \
    X(c, void, PKCS8_PRIV_KEY_INFO_free, (ossl *)) \
    X(c, void, EVP_PKEY_free, (ossl *)) \
    X(c, int, OPENSSL_sk_num, (const ossl *)) \
    X(c, void *, OPENSSL_sk_value, (const ossl *, int)) \
    X(c, void, OPENSSL_sk_free, (ossl *)) \
    X(c, void, ERR_clear_error, (void)) \
    X(c, ossl *, BIO_new, (const ossl *)) \
    X(c, const ossl *, BIO_s_mem, (void)) \
    X(c, int, BIO_write, (ossl *, const void *, int)) \
    X(c, int, BIO_read, (ossl *, void *, int)) \
    X(c, long, BIO_ctrl, (ossl *, int, long, void *)) \
    X(c, int, BIO_free, (ossl *)) \
    X(s, const ossl *, TLS_method, (void)) \
    X(s, ossl *, SSL_CTX_new, (const ossl *)) \
    X(s, void, SSL_CTX_free, (ossl *)) \
    X(s, long, SSL_CTX_ctrl, (ossl *, int, long, void *)) \
    X(s, int, SSL_CTX_set_default_verify_paths, (ossl *)) \
    X(s, void, SSL_CTX_set_verify, (ossl *, int, int (*)(int, ossl *))) \
    X(s, int, SSL_CTX_use_certificate, (ossl *, ossl *)) \
    X(s, int, SSL_CTX_use_PrivateKey, (ossl *, ossl *)) \
    X(s, int, SSL_CTX_check_private_key, (const ossl *)) \
    X(s, ossl *, SSL_new, (ossl *)) \
    X(s, void, SSL_free, (ossl *)) \
    X(s, void, SSL_set_bio, (ossl *, ossl *, ossl *)) \
    X(s, void, SSL_set_connect_state, (ossl *)) \
    X(s, void, SSL_set_accept_state, (ossl *)) \
    X(s, int, SSL_do_handshake, (ossl *)) \
    X(s, int, SSL_get_error, (const ossl *, int)) \
    X(s, int, SSL_read, (ossl *, void *, int)) \
    X(s, int, SSL_write, (ossl *, const void *, int)) \
    X(s, int, SSL_shutdown, (ossl *)) \
    X(s, long, SSL_ctrl, (ossl *, int, long, void *)) \
    X(s, int, SSL_set1_host, (ossl *, const char *)) \
    X(s, long, SSL_get_verify_result, (const ossl *)) \
    X(s, const ossl *, SSL_get_current_cipher, (const ossl *)) \
    X(s, const char *, SSL_CIPHER_standard_name, (const ossl *)) \
    X(s, uint32_t, SSL_CIPHER_get_id, (const ossl *)) \
    X(s, int, SSL_CIPHER_get_bits, (const ossl *, int *)) \
    X(s, int, SSL_version, (const ossl *)) \
    X(s, int, SSL_is_init_finished, (const ossl *))

#define DECL(lib, ret, name, args) static ret (*p_##name) args;
OSSL_FUNCS(DECL)
static ossl *(*p_SSL_get1_peer_certificate)(const ossl *);

static pthread_once_t ossl_once = PTHREAD_ONCE_INIT;
static int ossl_ok;

static void ossl_load(void)
{
    void *c = dlopen("libcrypto.so.3", RTLD_NOW | RTLD_LOCAL);
    void *s = c ? dlopen("libssl.so.3", RTLD_NOW | RTLD_LOCAL) : NULL;
    if (!s) {
        if (getenv("WB_DEBUG")) fprintf(stderr, "winbridge: no libcrypto.so.3/libssl.so.3: %s\n", dlerror());
        return;
    }
#define LOAD(lib, ret, name, args) \
    if (!(p_##name = (ret (*) args)dlsym(lib, #name))) { \
        if (getenv("WB_DEBUG")) fprintf(stderr, "winbridge: OpenSSL lacks %s\n", #name); \
        return; \
    }
    OSSL_FUNCS(LOAD)
    p_SSL_get1_peer_certificate = (ossl *(*)(const ossl *))dlsym(s, "SSL_get1_peer_certificate");
    if (!p_SSL_get1_peer_certificate) return;
    ossl_ok = 1;
}

static int ossl_ready(void)
{
    pthread_once(&ossl_once, ossl_load);
    return ossl_ok;
}

#define BIO_CTRL_PENDING               10
#define SSL_CTRL_SET_TLSEXT_HOSTNAME   55
#define SSL_CTRL_SET_MIN_PROTO_VERSION 123
#define SSL_CTRL_SET_MAX_PROTO_VERSION 124
#define SSL_CTRL_OPTIONS               32
#define SSL_OP_NO_RENEGOTIATION        0x40000000UL
#define SSL_ERROR_SSL                  1
#define SSL_ERROR_WANT_READ            2
#define SSL_ERROR_WANT_WRITE           3
#define SSL_ERROR_ZERO_RETURN          6
#define SSL_VERIFY_PEER                1

/* ---- randomness ---- */
static NTSTATUS do_random(wb_crypto_random *r)
{
    uint8_t *p = r->buf;
    uint32_t left = r->len;
    while (left) {
        ssize_t n = getrandom(p, left, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return STATUS_UNSUCCESSFUL;
        }
        p += n;
        left -= (uint32_t)n;
    }
    return STATUS_SUCCESS;
}

/* ---- hashes ---- */
typedef struct {
    ossl *md;            /* EVP_MD_CTX, or */
    ossl *hm;            /* HMAC_CTX */
    const ossl *type;
} hash_ctx;

static const ossl *digest(uint32_t alg)
{
    static const char *const names[] = { NULL, "MD5", "SHA1", "SHA256", "SHA384", "SHA512", "MD4" };
    return alg < sizeof names / sizeof *names && names[alg] ? p_EVP_get_digestbyname(names[alg]) : NULL;
}

static NTSTATUS do_hash(ULONG func, wb_crypto_hash *h)
{
    hash_ctx *c = (hash_ctx *)(uintptr_t)h->handle;
    switch (func) {
    case WB_CRYPTO_HASH_NEW: {
        const ossl *t = digest(h->alg);
        if (!t) return STATUS_NOT_SUPPORTED;
        c = calloc(1, sizeof *c);
        if (!c) return STATUS_NO_MEMORY;
        c->type = t;
        int ok;
        if (h->hmac) {
            static const uint8_t empty[1];
            c->hm = p_HMAC_CTX_new();
            ok = c->hm && p_HMAC_Init_ex(c->hm, h->len ? h->data : empty, (int)h->len, t, NULL);
        } else {
            c->md = p_EVP_MD_CTX_new();
            ok = c->md && p_EVP_DigestInit_ex(c->md, t, NULL);
        }
        if (!ok) {
            if (c->hm) p_HMAC_CTX_free(c->hm);
            if (c->md) p_EVP_MD_CTX_free(c->md);
            free(c);
            p_ERR_clear_error();
            return STATUS_NOT_SUPPORTED;            /* MD4 needs the legacy provider */
        }
        h->handle = (uint64_t)(uintptr_t)c;
        return STATUS_SUCCESS;
    }
    case WB_CRYPTO_HASH_DUP: {
        if (!c) return STATUS_INVALID_HANDLE;
        hash_ctx *n = calloc(1, sizeof *n);
        if (!n) return STATUS_NO_MEMORY;
        n->type = c->type;
        int ok;
        if (c->hm) ok = (n->hm = p_HMAC_CTX_new()) && p_HMAC_CTX_copy(n->hm, c->hm);
        else ok = (n->md = p_EVP_MD_CTX_new()) && p_EVP_MD_CTX_copy_ex(n->md, c->md);
        if (!ok) {
            if (n->hm) p_HMAC_CTX_free(n->hm);
            if (n->md) p_EVP_MD_CTX_free(n->md);
            free(n);
            return STATUS_NO_MEMORY;
        }
        h->handle = (uint64_t)(uintptr_t)n;
        return STATUS_SUCCESS;
    }
    case WB_CRYPTO_HASH_UPDATE:
        if (!c) return STATUS_INVALID_HANDLE;
        if (!h->len) return STATUS_SUCCESS;
        return (c->hm ? p_HMAC_Update(c->hm, h->data, h->len) : p_EVP_DigestUpdate(c->md, h->data, h->len))
            ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
    case WB_CRYPTO_HASH_FINISH: {
        if (!c) return STATUS_INVALID_HANDLE;
        unsigned n = 0;
        int ok;
        if (c->hm) ok = p_HMAC_Final(c->hm, h->out, &n) && p_HMAC_Init_ex(c->hm, NULL, 0, NULL, NULL);
        else ok = p_EVP_DigestFinal_ex(c->md, h->out, &n) && p_EVP_DigestInit_ex(c->md, c->type, NULL);
        h->out_len = n;
        return ok ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
    }
    case WB_CRYPTO_HASH_FREE:
        if (c) {
            if (c->hm) p_HMAC_CTX_free(c->hm);
            if (c->md) p_EVP_MD_CTX_free(c->md);
            free(c);
        }
        return STATUS_SUCCESS;
    }
    return STATUS_INVALID_PARAMETER;
}

/* ---- PKCS#12 ---- */
static int put_der(uint8_t **w, uint8_t *end, int len, uint32_t *total, int with_len)
{
    *total += (uint32_t)len + (with_len ? 4 : 0);
    if (*w + len + (with_len ? 4 : 0) > end) { *w = end + 1; return 0; }
    if (with_len) { memcpy(*w, &len, 4); *w += 4; }
    return 1;
}

static NTSTATUS do_pkcs12(wb_crypto_pkcs12 *p)
{
    const unsigned char *d = p->pfx;
    ossl *p12 = p_d2i_PKCS12(NULL, &d, p->pfx_len);
    p->result = 2;
    p->out_len = p->cert_count = p->key_len = 0;
    if (!p12) { p_ERR_clear_error(); return STATUS_SUCCESS; }
    const char *pw = p->password ? p->password : "";
    /* an absent and an empty password are tried both ways, as Windows does */
    if (!p_PKCS12_verify_mac(p12, pw, -1) && !(!*pw && p_PKCS12_verify_mac(p12, NULL, 0))) {
        p_PKCS12_free(p12);
        p_ERR_clear_error();
        p->result = 1;
        return STATUS_SUCCESS;
    }
    ossl *key = NULL, *cert = NULL, *ca = NULL;
    if (!p_PKCS12_parse(p12, pw, &key, &cert, &ca) && !(!*pw && p_PKCS12_parse(p12, NULL, &key, &cert, &ca))) {
        p_PKCS12_free(p12);
        p_ERR_clear_error();
        return STATUS_SUCCESS;
    }
    p_PKCS12_free(p12);
    uint8_t *w = p->out, *end = (uint8_t *)p->out + p->out_cap;
    uint32_t total = 0;
    int n_ca = ca ? p_OPENSSL_sk_num(ca) : 0;
    for (int i = -1; i < n_ca; i++) {
        ossl *x = i < 0 ? cert : p_OPENSSL_sk_value(ca, i);
        if (!x) continue;
        int len = p_i2d_X509(x, NULL);
        if (len <= 0) continue;
        if (put_der(&w, end, len, &total, 1)) { unsigned char *q = w; p_i2d_X509(x, &q); w += len; }
        p->cert_count++;
    }
    if (key) {
        ossl *p8 = p_EVP_PKEY2PKCS8(key);
        int len = p8 ? p_i2d_PKCS8_PRIV_KEY_INFO(p8, NULL) : 0;
        if (len > 0) {
            if (put_der(&w, end, len, &total, 0)) { unsigned char *q = w; p_i2d_PKCS8_PRIV_KEY_INFO(p8, &q); }
            p->key_len = (uint32_t)len;
        }
        if (p8) p_PKCS8_PRIV_KEY_INFO_free(p8);
        p_EVP_PKEY_free(key);
    }
    if (cert) p_X509_free(cert);
    for (int i = 0; i < n_ca; i++) p_X509_free(p_OPENSSL_sk_value(ca, i));
    if (ca) p_OPENSSL_sk_free(ca);
    p_ERR_clear_error();
    p->out_len = total;
    p->result = 0;
    return total > p->out_cap ? STATUS_BUFFER_TOO_SMALL : STATUS_SUCCESS;
}

/* ---- TLS ---- */
typedef struct {
    ossl *ctx, *ssl, *rbio, *wbio;
    uint32_t flags;
    uint32_t error;
} tls;

static int accept_any(int ok, ossl *store) { (void)ok; (void)store; return 1; }

static uint32_t verify_error(long v)
{
    switch (v) {
    case 0:  return WB_TLS_ERR_PROTOCOL;
    case 9: case 10: return WB_TLS_ERR_EXPIRED;              /* not yet valid, expired */
    case 62: return WB_TLS_ERR_NAME;                         /* hostname mismatch */
    case 2: case 18: case 19: case 20: case 21: return WB_TLS_ERR_UNTRUSTED;
    default: return WB_TLS_ERR_BAD_CERT;
    }
}

static NTSTATUS tls_new(wb_crypto_tls_new *n)
{
    n->error = WB_TLS_ERR_INTERNAL;
    tls *t = calloc(1, sizeof *t);
    if (!t) return STATUS_NO_MEMORY;
    t->flags = n->flags;
    int server = n->flags & WB_TLS_SERVER;
    t->ctx = p_SSL_CTX_new(p_TLS_method());
    if (!t->ctx) goto fail;
    p_SSL_CTX_ctrl(t->ctx, SSL_CTRL_SET_MIN_PROTO_VERSION, n->min_version ? n->min_version : 0x0301, NULL);
    p_SSL_CTX_ctrl(t->ctx, SSL_CTRL_SET_MAX_PROTO_VERSION, n->max_version ? n->max_version : 0x0303, NULL);
    p_SSL_CTX_ctrl(t->ctx, SSL_CTRL_OPTIONS, (long)SSL_OP_NO_RENEGOTIATION, NULL);
    if (server) {
        if (n->flags & WB_TLS_REQUEST_CLIENT) p_SSL_CTX_set_verify(t->ctx, SSL_VERIFY_PEER, accept_any);
    } else if (n->flags & WB_TLS_NO_VERIFY) {
        p_SSL_CTX_set_verify(t->ctx, 0, NULL);
    } else {
        p_SSL_CTX_set_default_verify_paths(t->ctx);
        p_SSL_CTX_set_verify(t->ctx, SSL_VERIFY_PEER, NULL);
    }
    if (n->cert && n->cert_len) {
        const unsigned char *d = n->cert;
        ossl *x = p_d2i_X509(NULL, &d, n->cert_len);
        d = n->key;
        ossl *k = n->key && n->key_len ? p_d2i_AutoPrivateKey(NULL, &d, n->key_len) : NULL;
        int ok = x && k && p_SSL_CTX_use_certificate(t->ctx, x) && p_SSL_CTX_use_PrivateKey(t->ctx, k)
                 && p_SSL_CTX_check_private_key(t->ctx);
        if (x) p_X509_free(x);
        if (k) p_EVP_PKEY_free(k);
        if (!ok) { n->error = WB_TLS_ERR_NO_CREDS; goto fail; }
    } else if (server) {
        n->error = WB_TLS_ERR_NO_CREDS;
        goto fail;
    }
    t->ssl = p_SSL_new(t->ctx);
    t->rbio = p_BIO_new(p_BIO_s_mem());
    t->wbio = p_BIO_new(p_BIO_s_mem());
    if (!t->ssl || !t->rbio || !t->wbio) goto fail;
    p_SSL_set_bio(t->ssl, t->rbio, t->wbio);                 /* the SSL owns both now */
    if (server) p_SSL_set_accept_state(t->ssl);
    else {
        p_SSL_set_connect_state(t->ssl);
        if (n->server_name && *n->server_name) {
            p_SSL_ctrl(t->ssl, SSL_CTRL_SET_TLSEXT_HOSTNAME, 0, (void *)n->server_name);
            if (!(n->flags & (WB_TLS_NO_VERIFY | WB_TLS_NO_NAME_CHECK))) p_SSL_set1_host(t->ssl, n->server_name);
        }
    }
    p_ERR_clear_error();
    n->handle = (uint64_t)(uintptr_t)t;
    n->error = 0;
    return STATUS_SUCCESS;
fail:
    if (t->ssl) p_SSL_free(t->ssl);
    if (!t->ssl || !t->rbio || !t->wbio) {                    /* not handed to the SSL yet */
        if (t->rbio) p_BIO_free(t->rbio);
        if (t->wbio) p_BIO_free(t->wbio);
    }
    if (t->ctx) p_SSL_CTX_free(t->ctx);
    free(t);
    p_ERR_clear_error();
    return STATUS_UNSUCCESSFUL;
}

static NTSTATUS tls_io(ULONG func, wb_crypto_tls_io *io)
{
    tls *t = (tls *)(uintptr_t)io->handle;
    if (!t) return STATUS_INVALID_HANDLE;
    switch (func) {
    case WB_CRYPTO_TLS_FEED:
        if (io->in_len && p_BIO_write(t->rbio, io->in, (int)io->in_len) != (int)io->in_len) return STATUS_NO_MEMORY;
        return STATUS_SUCCESS;
    case WB_CRYPTO_TLS_HANDSHAKE: {
        int r = p_SSL_do_handshake(t->ssl);
        io->error = 0;
        if (r == 1) io->state = WB_TLS_DONE;
        else {
            int e = p_SSL_get_error(t->ssl, r);
            if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) io->state = WB_TLS_CONTINUE;
            else {
                io->state = WB_TLS_FAIL;
                long v = p_SSL_get_verify_result(t->ssl);
                io->error = v ? verify_error(v) : WB_TLS_ERR_PROTOCOL;
                t->error = io->error;
            }
        }
        p_ERR_clear_error();
        return STATUS_SUCCESS;
    }
    case WB_CRYPTO_TLS_DRAIN: {
        long pending = p_BIO_ctrl(t->wbio, BIO_CTRL_PENDING, 0, NULL);
        uint32_t n = pending < (long)io->out_cap ? (uint32_t)pending : io->out_cap;
        int r = n ? p_BIO_read(t->wbio, io->out, (int)n) : 0;
        io->out_len = r > 0 ? (uint32_t)r : 0;
        io->more = (uint32_t)p_BIO_ctrl(t->wbio, BIO_CTRL_PENDING, 0, NULL);
        return STATUS_SUCCESS;
    }
    case WB_CRYPTO_TLS_WRITE: {
        if (!io->in_len) return STATUS_SUCCESS;
        int r = p_SSL_write(t->ssl, io->in, (int)io->in_len);
        p_ERR_clear_error();
        return r == (int)io->in_len ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
    }
    case WB_CRYPTO_TLS_READ: {
        int r = p_SSL_read(t->ssl, io->out, (int)io->out_cap);
        io->out_len = 0;
        io->error = 0;
        if (r > 0) { io->out_len = (uint32_t)r; io->state = WB_TLS_DONE; }
        else {
            int e = p_SSL_get_error(t->ssl, r);
            if (e == SSL_ERROR_ZERO_RETURN) io->state = WB_TLS_CLOSED;
            else if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) io->state = WB_TLS_WANT_INPUT;
            else { io->state = WB_TLS_FAIL; io->error = WB_TLS_ERR_PROTOCOL; }
        }
        p_ERR_clear_error();
        return STATUS_SUCCESS;
    }
    case WB_CRYPTO_TLS_PEER_CERT: {
        ossl *x = p_SSL_get1_peer_certificate(t->ssl);
        io->out_len = io->more = 0;
        if (!x) return STATUS_SUCCESS;
        int len = p_i2d_X509(x, NULL);
        if (len > 0) {
            io->more = (uint32_t)len;
            if ((uint32_t)len <= io->out_cap) { unsigned char *q = io->out; p_i2d_X509(x, &q); io->out_len = (uint32_t)len; }
        }
        p_X509_free(x);
        return io->out_len || !io->more ? STATUS_SUCCESS : STATUS_BUFFER_TOO_SMALL;
    }
    case WB_CRYPTO_TLS_SHUTDOWN:
        p_SSL_shutdown(t->ssl);
        p_ERR_clear_error();
        return STATUS_SUCCESS;
    case WB_CRYPTO_TLS_FREE:
        p_SSL_free(t->ssl);
        p_SSL_CTX_free(t->ctx);
        free(t);
        return STATUS_SUCCESS;
    }
    return STATUS_INVALID_PARAMETER;
}

static int has(const char *s, const char *sub) { return strstr(s, sub) != NULL; }

static NTSTATUS tls_info(wb_crypto_tls_info *i)
{
    tls *t = (tls *)(uintptr_t)i->handle;
    if (!t) return STATUS_INVALID_HANDLE;
    const ossl *c = p_SSL_get_current_cipher(t->ssl);
    if (!c) return STATUS_INVALID_PARAMETER;
    const char *n = p_SSL_CIPHER_standard_name(c);      /* TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384 */
    if (!n) n = "";
    i->version = (uint32_t)p_SSL_version(t->ssl);
    i->cipher_id = p_SSL_CIPHER_get_id(c) & 0xFFFF;
    i->cipher_bits = (uint32_t)p_SSL_CIPHER_get_bits(c, NULL);
    i->kx = has(n, "_ECDHE_") ? 2 : has(n, "_DHE_") ? 3 : 1;
    i->sig = has(n, "_ECDSA_") ? 2 : 1;
    i->hash = has(n, "_SHA384") ? WB_HASH_SHA384 : has(n, "_SHA256") ? WB_HASH_SHA256 : WB_HASH_SHA1;
    int tls13 = i->version >= 0x0304;
    if (has(n, "_GCM_") || has(n, "_CCM")) {
        i->aead = 1; i->explicit_iv = tls13 ? 0 : 8; i->mac_len = 16; i->block = 1;
    } else if (has(n, "CHACHA20")) {
        i->aead = 1; i->explicit_iv = 0; i->mac_len = 16; i->block = 1;
    } else {
        i->aead = 0;
        i->block = has(n, "3DES") ? 8 : 16;
        i->explicit_iv = i->version >= 0x0302 ? i->block : 0;
        i->mac_len = i->hash == WB_HASH_SHA384 ? 48 : i->hash == WB_HASH_SHA256 ? 32 : 20;
    }
    return STATUS_SUCCESS;
}

NTSTATUS wb_crypto_call(ULONG func, void *params)
{
    if (!params) return STATUS_INVALID_PARAMETER;
    if (func == WB_CRYPTO_RANDOM) return do_random(params);
    if (!ossl_ready()) return STATUS_NOT_SUPPORTED;
    switch (func) {
    case WB_CRYPTO_HASH_NEW: case WB_CRYPTO_HASH_DUP: case WB_CRYPTO_HASH_UPDATE:
    case WB_CRYPTO_HASH_FINISH: case WB_CRYPTO_HASH_FREE:
        return do_hash(func, params);
    case WB_CRYPTO_PKCS12:
        return do_pkcs12(params);
    case WB_CRYPTO_TLS_NEW:
        return tls_new(params);
    case WB_CRYPTO_TLS_INFO:
        return tls_info(params);
    case WB_CRYPTO_TLS_FEED: case WB_CRYPTO_TLS_HANDSHAKE: case WB_CRYPTO_TLS_DRAIN:
    case WB_CRYPTO_TLS_WRITE: case WB_CRYPTO_TLS_READ: case WB_CRYPTO_TLS_PEER_CERT:
    case WB_CRYPTO_TLS_SHUTDOWN: case WB_CRYPTO_TLS_FREE:
        return tls_io(func, params);
    }
    return STATUS_INVALID_PARAMETER;
}
