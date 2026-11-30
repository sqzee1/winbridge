/* decode.c - CryptDecodeObject(Ex) for the structures programs read out
 * of certificates themselves: alternative names, key usage, extended key
 * usage, basic constraints, key identifiers, public keys (also as a CSP
 * RSA public key blob), octet and bit strings, integers.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "c32.h"

#define X509_CERT_TO_BE_SIGNED  2
#define X509_PUBLIC_KEY_INFO    8
#define X509_ALTERNATE_NAME     12
#define X509_KEY_USAGE          14
#define X509_BASIC_CONSTRAINTS2 15
#define RSA_CSP_PUBLICKEYBLOB   19
#define X509_OCTET_STRING       25
#define X509_BITS               26
#define X509_INTEGER            27
#define X509_MULTI_BYTE_INTEGER 28
#define X509_ENHANCED_KEY_USAGE 36

#define CRYPT_DECODE_NOCOPY_FLAG 0x1
#define CRYPT_DECODE_ALLOC_FLAG  0x8000

typedef struct { BYTE *base; DWORD at; } fb;              /* base NULL: only measure */

static DWORD fb_take(fb *b, DWORD n, DWORD align)
{
    b->at = (b->at + align - 1) & ~(align - 1);
    DWORD off = b->at;
    b->at += n;
    return off;
}
#define AT(b, off) ((b)->base ? (void *)((b)->base + (off)) : NULL)

static BYTE *fb_copy(fb *b, const void *p, DWORD n)
{
    DWORD off = fb_take(b, n, 1);
    BYTE *d = AT(b, off);
    if (d) memcpy(d, p, n);
    return d;
}

static WCHAR *fb_wstr(fb *b, const der_el *e)
{
    int n = der_string(e, NULL, 0);
    DWORD off = fb_take(b, ((DWORD)n + 1) * 2, 2);
    WCHAR *w = AT(b, off);
    if (w) der_string(e, w, (DWORD)n + 1);
    return w;
}

static char *fb_oid(fb *b, der v)
{
    char tmp[128];
    int n = der_oid_str(v, tmp, sizeof tmp);
    if (n < 0) return NULL;
    return (char *)fb_copy(b, tmp, (DWORD)n + 1);
}

/* each decoder: 1 ok, 0 bad encoding */
static int dec_octets(der in, fb *b)
{
    der_el e;
    if (!der_expect(&in, 0x04, &e)) return 0;
    DWORD off = fb_take(b, sizeof(CRYPT_DATA_BLOB), 8);
    BYTE *d = fb_copy(b, e.val.p, e.val.n);
    CRYPT_DATA_BLOB *r = AT(b, off);
    if (r) { r->cbData = e.val.n; r->pbData = e.val.n ? d : NULL; }
    return 1;
}

static int dec_bits(der in, fb *b)
{
    der_el e;
    if (!der_expect(&in, 0x03, &e) || !e.val.n) return 0;
    DWORD off = fb_take(b, sizeof(CRYPT_BIT_BLOB), 8);
    BYTE *d = fb_copy(b, e.val.p + 1, e.val.n - 1);
    CRYPT_BIT_BLOB *r = AT(b, off);
    if (r) { r->cbData = e.val.n - 1; r->pbData = r->cbData ? d : NULL; r->cUnusedBits = e.val.p[0]; }
    return 1;
}

static int dec_mbint(der in, fb *b)
{
    der_el e;
    if (!der_expect(&in, 0x02, &e)) return 0;
    DWORD off = fb_take(b, sizeof(CRYPT_INTEGER_BLOB), 8);
    DWORD doff = fb_take(b, e.val.n, 1);
    CRYPT_INTEGER_BLOB *r = AT(b, off);
    BYTE *d = AT(b, doff);
    if (r) {
        for (DWORD i = 0; i < e.val.n; i++) d[i] = e.val.p[e.val.n - 1 - i];
        r->cbData = e.val.n;
        r->pbData = d;
    }
    return 1;
}

static int dec_int(der in, fb *b)
{
    der_el e;
    if (!der_expect(&in, 0x02, &e) || !e.val.n || e.val.n > 4) return 0;
    int32_t v = (e.val.p[0] & 0x80) ? -1 : 0;
    for (DWORD i = 0; i < e.val.n; i++) v = (int32_t)((uint32_t)v << 8 | e.val.p[i]);
    DWORD off = fb_take(b, 4, 4);
    int32_t *r = AT(b, off);
    if (r) *r = v;
    return 1;
}

static int dec_eku(der in, fb *b)
{
    der_el seq, o;
    if (!der_expect(&in, 0x30, &seq)) return 0;
    DWORD n = 0;
    der s = seq.val;
    while (der_expect(&s, 0x06, &o)) n++;
    DWORD off = fb_take(b, sizeof(CERT_ENHKEY_USAGE), 8);
    DWORD arr = fb_take(b, n * sizeof(char *), 8);
    CERT_ENHKEY_USAGE *r = AT(b, off);
    char **list = AT(b, arr);
    s = seq.val;
    for (DWORD i = 0; i < n; i++) {
        der_expect(&s, 0x06, &o);
        char *str = fb_oid(b, o.val);
        if (list) list[i] = str;
    }
    if (r) { r->cUsageIdentifier = n; r->rgpszUsageIdentifier = n ? list : NULL; }
    return 1;
}

typedef struct { BOOL fCA, fPathLenConstraint; DWORD dwPathLenConstraint; } basic_constraints2;

static int dec_basic2(der in, fb *b)
{
    der_el seq, e;
    if (!der_expect(&in, 0x30, &seq)) return 0;
    der s = seq.val;
    basic_constraints2 v = { 0, 0, 0 };
    if (der_expect(&s, 0x01, &e)) v.fCA = e.val.n && e.val.p[0];
    if (der_expect(&s, 0x02, &e)) {
        v.fPathLenConstraint = TRUE;
        for (DWORD i = 0; i < e.val.n && i < 4; i++) v.dwPathLenConstraint = v.dwPathLenConstraint << 8 | e.val.p[i];
    }
    DWORD off = fb_take(b, sizeof v, 4);
    basic_constraints2 *r = AT(b, off);
    if (r) *r = v;
    return 1;
}

typedef struct {
    DWORD dwAltNameChoice;
    union {
        void            *pOtherName;
        WCHAR           *pwsz;                               /* rfc822, DNS, URL */
        CERT_NAME_BLOB   DirectoryName;
        CRYPT_DATA_BLOB  IPAddress;
        char            *pszRegisteredID;
    } u;
} alt_entry;
typedef struct { DWORD cAltEntry; alt_entry *rgAltEntry; } alt_info;
typedef struct { char *pszObjId; CRYPT_OBJID_BLOB Value; } other_name;

static int dec_altname(der in, fb *b)
{
    der_el seq, g;
    if (!der_expect(&in, 0x30, &seq)) return 0;
    DWORD n = 0;
    der s = seq.val;
    while (der_next(&s, &g)) n++;
    DWORD off = fb_take(b, sizeof(alt_info), 8);
    DWORD arr = fb_take(b, n * sizeof(alt_entry), 8);
    alt_info *r = AT(b, off);
    alt_entry *list = AT(b, arr);
    s = seq.val;
    for (DWORD i = 0; i < n; i++) {
        der_next(&s, &g);
        DWORD choice = (g.tag & 0x1F) + 1;
        alt_entry tmp;
        memset(&tmp, 0, sizeof tmp);
        tmp.dwAltNameChoice = choice;
        der_el as = g;
        switch (choice) {
        case 2: case 3: case 7:                              /* rfc822Name, dNSName, URI: IA5String */
            as.tag = 0x16;
            tmp.u.pwsz = fb_wstr(b, &as);
            break;
        case 5: {                                            /* directoryName: [4] EXPLICIT Name */
            der x = g.val;
            der_el nm;
            if (der_expect(&x, 0x30, &nm)) {
                tmp.u.DirectoryName.cbData = nm.all.n;
                tmp.u.DirectoryName.pbData = fb_copy(b, nm.all.p, nm.all.n);
            }
            break;
        }
        case 8:                                              /* iPAddress: OCTET STRING */
            tmp.u.IPAddress.cbData = g.val.n;
            tmp.u.IPAddress.pbData = fb_copy(b, g.val.p, g.val.n);
            break;
        case 9:                                              /* registeredID: OID */
            tmp.u.pszRegisteredID = fb_oid(b, g.val);
            break;
        case 1: {                                            /* otherName: [0] { OID, [0] EXPLICIT value } */
            der x = g.val;
            der_el oid, val;
            DWORD oo = fb_take(b, sizeof(other_name), 8);
            other_name *on = AT(b, oo);
            if (der_expect(&x, 0x06, &oid)) {
                char *str = fb_oid(b, oid.val);
                BYTE *v = NULL;
                DWORD vl = 0;
                if (der_next(&x, &val)) { vl = val.val.n; v = fb_copy(b, val.val.p, vl); }
                if (on) { on->pszObjId = str; on->Value.cbData = vl; on->Value.pbData = v; }
            }
            tmp.u.pOtherName = on;
            break;
        }
        default:                                             /* x400Address, ediPartyName: raw */
            tmp.u.IPAddress.cbData = g.all.n;
            tmp.u.IPAddress.pbData = fb_copy(b, g.all.p, g.all.n);
            break;
        }
        if (list) list[i] = tmp;
    }
    if (r) { r->cAltEntry = n; r->rgAltEntry = n ? list : NULL; }
    return 1;
}

static int dec_pubkey(der in, fb *b)
{
    der_el seq, alg, oid, par, bits;
    if (!der_expect(&in, 0x30, &seq)) return 0;
    der s = seq.val;
    if (!der_expect(&s, 0x30, &alg) || !der_expect(&s, 0x03, &bits) || !bits.val.n) return 0;
    der a = alg.val;
    if (!der_expect(&a, 0x06, &oid)) return 0;
    DWORD off = fb_take(b, sizeof(CERT_PUBLIC_KEY_INFO), 8);
    CERT_PUBLIC_KEY_INFO tmp;
    memset(&tmp, 0, sizeof tmp);
    tmp.Algorithm.pszObjId = fb_oid(b, oid.val);
    if (der_next(&a, &par)) { tmp.Algorithm.Parameters.cbData = par.all.n; tmp.Algorithm.Parameters.pbData = fb_copy(b, par.all.p, par.all.n); }
    tmp.PublicKey.cUnusedBits = bits.val.p[0];
    tmp.PublicKey.cbData = bits.val.n - 1;
    tmp.PublicKey.pbData = fb_copy(b, bits.val.p + 1, bits.val.n - 1);
    CERT_PUBLIC_KEY_INFO *r = AT(b, off);
    if (r) *r = tmp;
    return 1;
}

/* RSAPublicKey { modulus, exponent } -> PUBLICKEYBLOB (BLOBHEADER, RSAPUBKEY, modulus LE) */
static int dec_rsa_blob(der in, fb *b)
{
    der_el seq, mod, ex;
    if (!der_expect(&in, 0x30, &seq)) return 0;
    der s = seq.val;
    if (!der_expect(&s, 0x02, &mod) || !der_expect(&s, 0x02, &ex) || ex.val.n > 4) return 0;
    const BYTE *m = mod.val.p;
    DWORD ml = mod.val.n;
    while (ml > 1 && !*m) { m++; ml--; }
    DWORD e = 0;
    for (DWORD i = 0; i < ex.val.n; i++) e = e << 8 | ex.val.p[i];
    DWORD off = fb_take(b, 8 + 12 + ml, 4);
    BYTE *r = AT(b, off);
    if (r) {
        r[0] = 6; r[1] = 2; r[2] = r[3] = 0;                 /* PUBLICKEYBLOB, CUR_BLOB_VERSION */
        DWORD alg = 0xA400, magic = 0x31415352, bitlen = ml * 8;   /* CALG_RSA_KEYX, "RSA1" */
        memcpy(r + 4, &alg, 4);
        memcpy(r + 8, &magic, 4);
        memcpy(r + 12, &bitlen, 4);
        memcpy(r + 16, &e, 4);
        for (DWORD i = 0; i < ml; i++) r[20 + i] = m[ml - 1 - i];
    }
    return 1;
}

typedef int (*decoder)(der, fb *);

static decoder pick(const char *type)
{
    ULONG_PTR id = (ULONG_PTR)type;
    if (id <= 0xFFFF) {
        switch (id) {
        case X509_PUBLIC_KEY_INFO:    return dec_pubkey;
        case X509_ALTERNATE_NAME:     return dec_altname;
        case X509_KEY_USAGE:
        case X509_BITS:               return dec_bits;
        case X509_BASIC_CONSTRAINTS2: return dec_basic2;
        case RSA_CSP_PUBLICKEYBLOB:   return dec_rsa_blob;
        case X509_OCTET_STRING:       return dec_octets;
        case X509_INTEGER:            return dec_int;
        case X509_MULTI_BYTE_INTEGER: return dec_mbint;
        case X509_ENHANCED_KEY_USAGE: return dec_eku;
        }
        return NULL;
    }
    static const struct { const char *oid; decoder d; } by_oid[] = {
        { "2.5.29.17", dec_altname }, { "2.5.29.18", dec_altname }, { "2.5.29.7", dec_altname }, { "2.5.29.8", dec_altname },
        { "2.5.29.15", dec_bits }, { "2.5.29.37", dec_eku }, { "2.5.29.19", dec_basic2 }, { "2.5.29.14", dec_octets },
    };
    for (unsigned i = 0; i < sizeof by_oid / sizeof *by_oid; i++) if (!c32_strcmp(by_oid[i].oid, type)) return by_oid[i].d;
    return NULL;
}

typedef struct { DWORD cbSize; void *(*pfnAlloc)(SIZE_T); void (*pfnFree)(void *); } decode_para;

EXPORT BOOL CryptDecodeObjectEx(DWORD enc, const char *type, const BYTE *p, DWORD n, DWORD flags,
                                const decode_para *para, void *out, DWORD *cb)
{
    (void)enc;
    if (!type || !cb || (!p && n)) { SetLastError(E_INVALIDARG_); return FALSE; }
    decoder d = pick(type);
    if (!d) { SetLastError(ERROR_FILE_NOT_FOUND); return FALSE; }     /* no decoder installed */
    der in = { p, n };
    fb b = { NULL, 0 };
    if (!d(in, &b)) { SetLastError(CRYPT_E_ASN1_BADTAG); return FALSE; }
    DWORD need = b.at ? b.at : 1;
    if (flags & CRYPT_DECODE_ALLOC_FLAG) {
        if (!out) { SetLastError(E_INVALIDARG_); return FALSE; }
        BYTE *mem = para && para->cbSize >= sizeof *para && para->pfnAlloc ? para->pfnAlloc(need) : LocalAlloc(0x40, need);
        if (!mem) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return FALSE; }
        b.base = mem;
        b.at = 0;
        d(in, &b);
        *(void **)out = mem;
        *cb = need;
        return TRUE;
    }
    if (!out) { *cb = need; return TRUE; }
    if (*cb < need) { *cb = need; SetLastError(ERROR_MORE_DATA); return FALSE; }
    memset(out, 0, need);
    b.base = out;
    b.at = 0;
    d(in, &b);
    *cb = need;
    return TRUE;
}

EXPORT BOOL CryptDecodeObject(DWORD enc, const char *type, const BYTE *p, DWORD n, DWORD flags, void *out, DWORD *cb)
{
    return CryptDecodeObjectEx(enc, type, p, n, flags & ~CRYPT_DECODE_ALLOC_FLAG, NULL, out, cb);
}
