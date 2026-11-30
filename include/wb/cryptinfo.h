/* cryptinfo.h - cryptography through NtWbUnixCall(WB_UNIX_CRYPTO) (phase 8d).
 *
 * The host side (src/wbcore/crypto.c) loads the host's libcrypto.so.3 and
 * libssl.so.3 with dlopen on first use; nothing links against them, so a
 * host without OpenSSL only loses these calls (STATUS_NOT_SUPPORTED).
 * Randomness never needs them (getrandom).
 *
 * Users: bcryptprimitives (ProcessPrng), bcrypt (random, hashes, HMAC),
 * advapi32 (RtlGenRandom, the legacy CryptoAPI hashes), crypt32 (PFX import,
 * DPAPI) and secur32 (Schannel over a memory-BIO SSL object).
 *
 * Handles are host pointers carried as 64-bit values; the PE side treats
 * them as opaque.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef WB_CRYPTINFO_H
#define WB_CRYPTINFO_H

#include <stdint.h>

#define WB_UNIX_CRYPTO 7

enum {
    WB_CRYPTO_RANDOM = 1,       /* wb_crypto_random */
    WB_CRYPTO_HASH_NEW,         /* wb_crypto_hash: alg, key (HMAC when key_len or hmac) -> handle */
    WB_CRYPTO_HASH_DUP,         /* wb_crypto_hash: handle -> new handle */
    WB_CRYPTO_HASH_UPDATE,      /* wb_crypto_hash: handle, data */
    WB_CRYPTO_HASH_FINISH,      /* wb_crypto_hash: handle -> out (len = digest size); the handle restarts */
    WB_CRYPTO_HASH_FREE,        /* wb_crypto_hash: handle */
    WB_CRYPTO_PKCS12,           /* wb_crypto_pkcs12 */
    WB_CRYPTO_TLS_NEW,          /* wb_crypto_tls_new */
    WB_CRYPTO_TLS_FEED,         /* wb_crypto_tls_io: in -> (all taken) */
    WB_CRYPTO_TLS_HANDSHAKE,    /* wb_crypto_tls_io: -> state, error */
    WB_CRYPTO_TLS_DRAIN,        /* wb_crypto_tls_io: out (cap) -> out_len, more */
    WB_CRYPTO_TLS_WRITE,        /* wb_crypto_tls_io: in = plaintext -> records left for DRAIN */
    WB_CRYPTO_TLS_READ,         /* wb_crypto_tls_io: out (cap) -> out_len, state */
    WB_CRYPTO_TLS_INFO,         /* wb_crypto_tls_info */
    WB_CRYPTO_TLS_PEER_CERT,    /* wb_crypto_tls_io: out (cap) -> out_len (DER, 0 = none), more = needed size */
    WB_CRYPTO_TLS_SHUTDOWN,     /* wb_crypto_tls_io: queues close_notify */
    WB_CRYPTO_TLS_FREE,         /* wb_crypto_tls_io: handle */
};

typedef struct { void *buf; uint32_t len; } wb_crypto_random;

enum { WB_HASH_MD5 = 1, WB_HASH_SHA1, WB_HASH_SHA256, WB_HASH_SHA384, WB_HASH_SHA512, WB_HASH_MD4 };

typedef struct {
    uint64_t    handle;
    uint32_t    alg;            /* WB_HASH_* (NEW) */
    uint32_t    hmac;           /* NEW: nonzero = HMAC with key (an empty key is valid) */
    const void *data;           /* NEW: HMAC key; UPDATE: data */
    uint32_t    len;
    uint32_t    out_len;        /* FINISH: digest size written */
    void       *out;            /* FINISH: room for 64 bytes */
} wb_crypto_hash;

/* PKCS#12: the first certificate is the one with the private key (or the
 * first one at all); the rest follow. Outputs are host-allocated nowhere:
 * the caller gives room and gets the sizes back (STATUS_BUFFER_TOO_SMALL
 * when out is too small, with the sizes filled). */
typedef struct {
    const void *pfx;
    uint32_t    pfx_len;
    uint32_t    result;         /* 0 ok, 1 bad password, 2 bad data */
    const char *password;       /* UTF-8, NUL-terminated; NULL = none */
    void       *out;            /* certs: [u32 len][DER]...; then the key */
    uint32_t    out_cap;
    uint32_t    out_len;
    uint32_t    cert_count;
    uint32_t    key_len;        /* PKCS#8 DER at out + out_len - key_len; 0 = no key */
} wb_crypto_pkcs12;

enum {                          /* wb_crypto_tls_new.flags */
    WB_TLS_SERVER          = 1,
    WB_TLS_NO_VERIFY       = 2, /* client: do not check the server's chain or name */
    WB_TLS_NO_NAME_CHECK   = 4,
    WB_TLS_REQUEST_CLIENT  = 8, /* server: ask the client for a certificate */
};

typedef struct {
    uint64_t    handle;         /* out */
    uint32_t    flags;
    uint32_t    min_version;    /* 0x0301 TLS 1.0 .. 0x0303 TLS 1.2; 0 = default */
    uint32_t    max_version;
    uint32_t    error;          /* out: WB_TLS_ERR_* */
    const char *server_name;    /* client: SNI and name check, UTF-8; NULL = none */
    const void *cert;           /* DER, may be NULL for a client */
    const void *key;            /* PKCS#8 or traditional DER */
    uint32_t    cert_len, key_len;
} wb_crypto_tls_new;

enum {                          /* wb_crypto_tls_io.state */
    WB_TLS_CONTINUE = 0,        /* handshake: more input needed (drain output first) */
    WB_TLS_DONE,                /* handshake finished */
    WB_TLS_FAIL,                /* error: see error */
    WB_TLS_CLOSED,              /* read: peer sent close_notify */
    WB_TLS_WANT_INPUT,          /* read: nothing decrypted */
};

enum {                          /* error */
    WB_TLS_ERR_NONE = 0,
    WB_TLS_ERR_INTERNAL,
    WB_TLS_ERR_PROTOCOL,        /* bad record, alert received, version mismatch */
    WB_TLS_ERR_UNTRUSTED,       /* chain does not reach a trusted root */
    WB_TLS_ERR_EXPIRED,
    WB_TLS_ERR_NAME,            /* certificate not valid for server_name */
    WB_TLS_ERR_BAD_CERT,        /* other certificate problems */
    WB_TLS_ERR_NO_CREDS,        /* certificate/key unusable */
    WB_TLS_ERR_ALGORITHM,       /* no common protocol or cipher */
};

typedef struct {
    uint64_t    handle;
    const void *in;
    void       *out;
    uint32_t    in_len;
    uint32_t    out_cap;
    uint32_t    out_len;
    uint32_t    more;           /* DRAIN: bytes still pending */
    uint32_t    state;
    uint32_t    error;
} wb_crypto_tls_io;

typedef struct {
    uint64_t handle;
    uint32_t version;           /* 0x0303 ... */
    uint32_t cipher_id;         /* IANA cipher suite number */
    uint32_t cipher_bits;
    uint32_t aead;              /* 1: GCM/CCM/ChaCha20-Poly1305 */
    uint32_t explicit_iv;       /* bytes of per-record nonce/IV after the header */
    uint32_t mac_len;           /* tag or MAC size */
    uint32_t block;             /* cipher block size (CBC padding), 1 for AEAD/stream */
    uint32_t kx;                /* 1 RSA, 2 ECDHE, 3 DHE */
    uint32_t sig;               /* 1 RSA, 2 ECDSA */
    uint32_t hash;              /* WB_HASH_* of the PRF/MAC */
    uint32_t pad;
} wb_crypto_tls_info;

#endif
