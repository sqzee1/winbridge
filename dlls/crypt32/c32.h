/* c32.h - crypt32 internals shared by its sources (phase 8d).
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef C32_H
#define C32_H

#include "wb/minidll.h"
#include "wb/cryptinfo.h"

/* ---- public structures (wincrypt.h layouts) ---- */
typedef struct { DWORD cbData; BYTE *pbData; } CRYPT_DATA_BLOB, CRYPT_INTEGER_BLOB, CERT_NAME_BLOB, CRYPT_OBJID_BLOB, DATA_BLOB;
typedef struct { DWORD cbData; BYTE *pbData; DWORD cUnusedBits; } CRYPT_BIT_BLOB;
typedef struct { char *pszObjId; CRYPT_OBJID_BLOB Parameters; } CRYPT_ALGORITHM_IDENTIFIER;
typedef struct { CRYPT_ALGORITHM_IDENTIFIER Algorithm; CRYPT_BIT_BLOB PublicKey; } CERT_PUBLIC_KEY_INFO;
typedef struct { char *pszObjId; BOOL fCritical; CRYPT_OBJID_BLOB Value; } CERT_EXTENSION;
typedef struct { DWORD dwLowDateTime, dwHighDateTime; } FILETIME;

typedef struct {
    DWORD                      dwVersion;
    CRYPT_INTEGER_BLOB         SerialNumber;
    CRYPT_ALGORITHM_IDENTIFIER SignatureAlgorithm;
    CERT_NAME_BLOB             Issuer;
    FILETIME                   NotBefore, NotAfter;
    CERT_NAME_BLOB             Subject;
    CERT_PUBLIC_KEY_INFO       SubjectPublicKeyInfo;
    CRYPT_BIT_BLOB             IssuerUniqueId, SubjectUniqueId;
    DWORD                      cExtension;
    CERT_EXTENSION            *rgExtension;
} CERT_INFO;

typedef struct {
    DWORD      dwCertEncodingType;
    BYTE      *pbCertEncoded;
    DWORD      cbCertEncoded;
    CERT_INFO *pCertInfo;
    void      *hCertStore;
} CERT_CONTEXT;

typedef struct { DWORD cUsageIdentifier; char **rgpszUsageIdentifier; } CERT_ENHKEY_USAGE;

typedef struct {
    WCHAR *pwszContainerName;
    WCHAR *pwszProvName;
    DWORD  dwProvType;
    DWORD  dwFlags;
    DWORD  cProvParam;
    void  *rgProvParam;
    DWORD  dwKeySpec;
} CRYPT_KEY_PROV_INFO;

#define X509_ASN_ENCODING   0x00000001
#define PKCS_7_ASN_ENCODING 0x00010000

#define CRYPT_E_NOT_FOUND       0x80092004
#define CRYPT_E_EXISTS          0x80092005
#define CRYPT_E_ASN1_BADTAG     0x8009310B
#define CRYPT_E_ASN1_CORRUPT    0x80093100
#define CRYPT_E_ASN1_EOD        0x80093102
#define CRYPT_E_BAD_ENCODE      0x80092002
#define CRYPT_E_NO_MATCH        0x80092009
#define E_INVALIDARG_           0x80070057
#define ERROR_INVALID_PARAMETER 87
#define ERROR_MORE_DATA         234
#define ERROR_INVALID_DATA      13
#define ERROR_FILE_NOT_FOUND    2
#define ERROR_NOT_ENOUGH_MEMORY 8
#define ERROR_INVALID_PASSWORD  86
#define ERROR_CALL_NOT_IMPLEMENTED 120
#define ERROR_INVALID_HANDLE    6
#define NTE_BAD_DATA            0x80090005

/* property ids */
#define CERT_KEY_PROV_INFO_PROP_ID     2
#define CERT_SHA1_HASH_PROP_ID         3
#define CERT_MD5_HASH_PROP_ID          4
#define CERT_KEY_SPEC_PROP_ID          6
#define CERT_ENHKEY_USAGE_PROP_ID      9
#define CERT_FRIENDLY_NAME_PROP_ID     11
#define CERT_ACCESS_STATE_PROP_ID      14
#define CERT_KEY_IDENTIFIER_PROP_ID    20
#define CERT_SIGNATURE_HASH_PROP_ID    15
#define CERT_SHA256_HASH_PROP_ID       107
/* WinBridge's own: the PKCS#8 private key of a PFX import (user range) */
#define WB_PRIVATE_KEY_PROP_ID         0xFFF0

/* ---- DER ---- */
typedef struct { const BYTE *p; DWORD n; } der;           /* a slice */
typedef struct { BYTE tag; der all, val; } der_el;          /* all: tag..end, val: contents */

int  der_next(der *in, der_el *e);                          /* 1 ok; advances in */
int  der_expect(der *in, BYTE tag, der_el *e);
int  der_oid_str(der v, char *out, DWORD cap);               /* dotted, NUL; length or -1 */
int  der_oid_enc(const char *s, BYTE *out, DWORD cap);       /* contents only; length or -1 */
int  der_time(const der_el *e, FILETIME *ft);
int  der_string(const der_el *e, WCHAR *out, DWORD cap);     /* any ASN.1 string to UTF-16; length */

/* ---- names ---- */
DWORD name_to_str(const CERT_NAME_BLOB *name, DWORD type, WCHAR *out, DWORD cap);   /* chars incl NUL */
int   name_attr(const CERT_NAME_BLOB *name, const char *oid, WCHAR *out, DWORD cap); /* length or -1 */

/* ---- contexts and stores ---- */
typedef struct prop {
    struct prop *next;
    DWORD id, len;
    BYTE  data[];
} prop;

typedef struct c_ctx {
    CERT_CONTEXT  pub;
    CERT_INFO     info;
    LONG          refs;
    struct store *store;            /* the store holding it, NULL for a free-standing context */
    struct c_ctx *next;             /* in the store */
    prop         *props;
    int           deleted;
} c_ctx;

typedef struct store {
    DWORD         magic;
    LONG          refs;             /* header: handles + contexts pointing here */
    LONG          handles;          /* open handles (collections and the system table count) */
    DWORD         kind;             /* 0 memory, 1 collection */
    c_ctx        *head;
    struct store *members[16];
    DWORD         n_members;
    DWORD         flags;
} store;

#define STORE_MAGIC 0x53544F52

c_ctx *ctx_from(const CERT_CONTEXT *c);
c_ctx *ctx_parse(const BYTE *der, DWORD len);               /* refs = 1, no store */
void   ctx_release(c_ctx *c);
c_ctx *ctx_add(store *s, const BYTE *der, DWORD len, DWORD disposition, int *added);
store *store_new(DWORD kind);
void   store_lock(void);
void   store_unlock(void);
int    prop_set(c_ctx *c, DWORD id, const void *data, DWORD len);
prop  *prop_get(c_ctx *c, DWORD id);
int    hash_buf(ULONG alg, const void *data, DWORD len, BYTE *out);   /* digest size or 0 */
void   load_host_roots(store *s);
int    b64_decode(const char *s, DWORD n, BYTE *out, DWORD *skip);   /* bytes or -1; out may be NULL */
c_ctx *store_enum(store *s, c_ctx *prev);                  /* next context (+1 ref), releases prev */

/* exported functions used across files */
BOOL CertCloseStore(void *h, DWORD flags);
BOOL CertFreeCertificateContext(const CERT_CONTEXT *c);
const CERT_CONTEXT *CertDuplicateCertificateContext(const CERT_CONTEXT *c);
BOOL CertGetCertificateContextProperty(const CERT_CONTEXT *c, DWORD id, void *data, DWORD *len);
BOOL CertSetCertificateContextProperty(const CERT_CONTEXT *c, DWORD id, DWORD flags, const void *data);
CERT_EXTENSION *CertFindExtension(const char *oid, DWORD n, CERT_EXTENSION *ext);

/* small helpers */
static inline int c32_strcmp(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return (BYTE)*a - (BYTE)*b; }
static inline char *strstr_(const char *h, const char *n)
{
    for (; *h; h++) {
        const char *a = h, *b = n;
        while (*a && *b && *a == *b) { a++; b++; }
        if (!*b) return (char *)h;
    }
    return NULL;
}
static inline void random_bytes_(void *p, DWORD n)
{
    wb_crypto_random r = { p, n };
    NtWbUnixCall(WB_UNIX_CRYPTO, WB_CRYPTO_RANDOM, &r);
}
static inline WCHAR c32_up(WCHAR c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }

IMPORT HANDLE CreateFileW(LPCWSTR, DWORD, DWORD, void *, DWORD, DWORD, HANDLE);
IMPORT BOOL   ReadFile(HANDLE, void *, DWORD, DWORD *, void *);
IMPORT DWORD  GetFileSize(HANDLE, DWORD *);
IMPORT BOOL   CloseHandle(HANDLE);
IMPORT void   GetSystemTimeAsFileTime(FILETIME *);

#endif
