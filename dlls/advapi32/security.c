/* security.c - the security API as a single-user system sees it.
 *
 * WinBridge has no security model of its own: the Linux user owns the
 * process and Linux permissions decide. So there is one user
 * (S-1-5-21-1000-1000-1000-1001, named after USERNAME) at medium integrity,
 * not elevated, in Everyone/Users/Authenticated Users. Tokens are plain
 * event handles that only exist so they can be closed; files report a
 * NULL DACL (everyone may do anything) and access checks grant what is
 * asked. Privileges can be looked up but are never granted.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "wb/ntdllapi.h"
#include "wb/wintypes.h"
#include "wb/cryptinfo.h"

#define ADV __attribute__((used))

#define ERROR_FILE_NOT_FOUND    2
#define ERROR_NOT_ALL_ASSIGNED  1300
#define ERROR_NO_SUCH_PRIVILEGE 1313
#define ERROR_NONE_MAPPED       1332

__declspec(dllimport) void   SetLastError(DWORD);
__declspec(dllimport) HANDLE CreateEventW(LPSECURITY_ATTRIBUTES, BOOL, BOOL, LPCWSTR);
__declspec(dllimport) HANDLE GetProcessHeap(void);
__declspec(dllimport) HLOCAL LocalAlloc(UINT, SIZE_T);
__declspec(dllimport) HLOCAL LocalFree(HLOCAL);
__declspec(dllimport) DWORD  GetFileAttributesW(LPCWSTR);
__declspec(dllimport) DWORD  GetEnvironmentVariableW(LPCWSTR, LPWSTR, DWORD);
__declspec(dllimport) BOOL   GetComputerNameW(LPWSTR, LPDWORD);

void  *memcpy(void *d, const void *s, size_t n);
void  *memset(void *d, int c, size_t n);
size_t wcslen(const WCHAR *s);

typedef struct {
    BYTE  Revision, SubAuthorityCount;
    BYTE  IdentifierAuthority[6];
    DWORD SubAuthority[1];
} SID, *PSID;

typedef struct { BYTE Value[6]; } SID_IDENTIFIER_AUTHORITY;
typedef struct { PSID Sid; DWORD Attributes; } SID_AND_ATTRIBUTES;
typedef struct { DWORD LowPart; LONG HighPart; } LUID;
typedef struct { DWORD GenericRead, GenericWrite, GenericExecute, GenericAll; } GENERIC_MAPPING;

static DWORD sid_len(const SID *s) { return 8 + 4u * s->SubAuthorityCount; }

/* the well-known SIDs this system uses, as {authority, count, subauthorities...} */
typedef struct { BYTE auth, count; DWORD sub[5]; } sid_desc;
static const sid_desc sid_user      = { 5, 5, { 21, 1000, 1000, 1000, 1001 } };
static const sid_desc sid_everyone  = { 1, 1, { 0 } };
static const sid_desc sid_users     = { 5, 2, { 32, 545 } };
static const sid_desc sid_authusers = { 5, 1, { 11 } };
static const sid_desc sid_medium    = { 16, 1, { 0x2000 } };

/* writes the SID at p, returns its length */
static DWORD put_sid(uint8_t *p, const sid_desc *d)
{
    SID *s = (SID *)p;
    s->Revision = 1;
    s->SubAuthorityCount = d->count;
    memset(s->IdentifierAuthority, 0, 6);
    s->IdentifierAuthority[5] = d->auth;
    memcpy(s->SubAuthority, d->sub, 4u * d->count);
    return sid_len(s);
}

static BOOL sid_is(const SID *s, const sid_desc *d)
{
    if (s->Revision != 1 || s->SubAuthorityCount != d->count || s->IdentifierAuthority[5] != d->auth) return FALSE;
    for (int i = 0; i < 5; i++) if (s->IdentifierAuthority[i]) return FALSE;
    for (int i = 0; i < d->count; i++) if (s->SubAuthority[i] != d->sub[i]) return FALSE;
    return TRUE;
}

/* ---------------- SIDs ---------------- */

ADV BOOL AllocateAndInitializeSid(const SID_IDENTIFIER_AUTHORITY *auth, BYTE count,
                                  DWORD s0, DWORD s1, DWORD s2, DWORD s3, DWORD s4, DWORD s5, DWORD s6, DWORD s7,
                                  PSID *out)
{
    if (count > 8) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    SID *s = RtlAllocateHeap(GetProcessHeap(), 0, 8 + 4u * (count ? count : 1));
    if (!s) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return FALSE; }
    DWORD sub[8] = { s0, s1, s2, s3, s4, s5, s6, s7 };
    s->Revision = 1;
    s->SubAuthorityCount = count;
    memcpy(s->IdentifierAuthority, auth->Value, 6);
    memcpy(s->SubAuthority, sub, 4u * count);
    *out = s;
    return TRUE;
}

ADV PVOID FreeSid(PSID sid)
{
    RtlFreeHeap(GetProcessHeap(), 0, sid);
    return NULL;
}

ADV DWORD  GetLengthSid(PSID sid)                 { return sid_len(sid); }
ADV PDWORD GetSidSubAuthority(PSID sid, DWORD n)  { return &sid->SubAuthority[n]; }
ADV BYTE  *GetSidSubAuthorityCount(PSID sid)      { return &sid->SubAuthorityCount; }

ADV BOOL CopySid(DWORD len, PSID dst, PSID src)
{
    DWORD n = sid_len(src);
    if (len < n) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
    memcpy(dst, src, n);
    return TRUE;
}

/* ---------------- tokens ---------------- */

static BOOL new_token(HANDLE *out)
{
    *out = CreateEventW(NULL, TRUE, FALSE, NULL);
    return *out != NULL;
}

ADV BOOL OpenProcessToken(HANDLE process, DWORD access, HANDLE *token)
{
    (void)process; (void)access;
    return new_token(token);
}

ADV BOOL OpenThreadToken(HANDLE thread, DWORD access, BOOL self, HANDLE *token)
{
    (void)thread; (void)access; (void)self;
    *token = NULL;
    SetLastError(1008);                                 /* ERROR_NO_TOKEN: threads do not impersonate */
    return FALSE;
}

ADV BOOL DuplicateToken(HANDLE token, int level, HANDLE *out)
{
    (void)token; (void)level;
    return new_token(out);
}

enum { TokenUser = 1, TokenGroups = 2, TokenPrivileges = 3, TokenOwner = 4, TokenPrimaryGroup = 5,
       TokenType = 8, TokenImpersonationLevel = 9, TokenSessionId = 12, TokenElevationType = 18,
       TokenElevation = 20, TokenIntegrityLevel = 25, TokenIsAppContainer = 29 };

/* one SID_AND_ATTRIBUTES (or a bare PSID, for owner/primary group) followed by the SID */
static DWORD token_sid(uint8_t *buf, DWORD len, const sid_desc *d, DWORD attrs, BOOL with_attrs)
{
    DWORD head = with_attrs ? sizeof(SID_AND_ATTRIBUTES) : sizeof(PSID);
    DWORD need = head + 8 + 4u * d->count;
    if (len >= need) {
        put_sid(buf + head, d);
        *(PSID *)buf = (PSID)(buf + head);
        if (with_attrs) ((SID_AND_ATTRIBUTES *)buf)->Attributes = attrs;
    }
    return need;
}

ADV BOOL GetTokenInformation(HANDLE token, int cls, LPVOID info, DWORD len, LPDWORD ret_len)
{
    (void)token;
    uint8_t *b = info;
    DWORD need;
    if (!b) len = 0;
    switch (cls) {
    case TokenUser:         need = token_sid(b, len, &sid_user, 0, TRUE); break;
    case TokenOwner:
    case TokenPrimaryGroup: need = token_sid(b, len, &sid_user, 0, FALSE); break;
    case TokenIntegrityLevel: need = token_sid(b, len, &sid_medium, 0x20 /* SE_GROUP_INTEGRITY */, TRUE); break;
    case TokenGroups: {
        static const sid_desc *groups[] = { &sid_everyone, &sid_users, &sid_authusers };
        DWORD n = 3, head = 8 + n * sizeof(SID_AND_ATTRIBUTES);
        need = head;
        for (DWORD i = 0; i < n; i++) need += 8 + 4u * groups[i]->count;
        if (len >= need) {
            *(DWORD *)b = n;
            SID_AND_ATTRIBUTES *g = (SID_AND_ATTRIBUTES *)(b + 8);
            uint8_t *p = b + head;
            for (DWORD i = 0; i < n; i++) {
                g[i].Sid = (PSID)p;
                g[i].Attributes = 7;                     /* mandatory, enabled by default, enabled */
                p += put_sid(p, groups[i]);
            }
        }
        break;
    }
    case TokenPrivileges:
        need = 4;
        if (len >= need) *(DWORD *)b = 0;
        break;
    case TokenType:           need = 4; if (len >= need) *(DWORD *)b = 1; break;   /* TokenPrimary */
    case TokenImpersonationLevel: need = 4; if (len >= need) *(DWORD *)b = 0; break;
    case TokenSessionId:      need = 4; if (len >= need) *(DWORD *)b = 1; break;
    case TokenElevationType:  need = 4; if (len >= need) *(DWORD *)b = 1; break;   /* TokenElevationTypeDefault */
    case TokenElevation:      need = 4; if (len >= need) *(DWORD *)b = 0; break;
    case TokenIsAppContainer: need = 4; if (len >= need) *(DWORD *)b = 0; break;
    default:
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (ret_len) *ret_len = need;
    if (len < need) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
    return TRUE;
}

/* succeeds, but nothing is granted: GetLastError tells callers so */
ADV BOOL AdjustTokenPrivileges(HANDLE token, BOOL disable_all, LPVOID new_state, DWORD len, LPVOID prev, LPDWORD ret_len)
{
    (void)token; (void)disable_all; (void)new_state;
    if (prev && len >= 4) *(DWORD *)prev = 0;
    if (ret_len) *ret_len = 4;
    SetLastError(ERROR_NOT_ALL_ASSIGNED);
    return TRUE;
}

static const struct { const char *name; DWORD luid; } privileges[] = {
    { "SeCreateTokenPrivilege", 2 },          { "SeAssignPrimaryTokenPrivilege", 3 },
    { "SeLockMemoryPrivilege", 4 },           { "SeIncreaseQuotaPrivilege", 5 },
    { "SeMachineAccountPrivilege", 6 },       { "SeTcbPrivilege", 7 },
    { "SeSecurityPrivilege", 8 },             { "SeTakeOwnershipPrivilege", 9 },
    { "SeLoadDriverPrivilege", 10 },          { "SeSystemProfilePrivilege", 11 },
    { "SeSystemtimePrivilege", 12 },          { "SeProfileSingleProcessPrivilege", 13 },
    { "SeIncreaseBasePriorityPrivilege", 14 }, { "SeCreatePagefilePrivilege", 15 },
    { "SeCreatePermanentPrivilege", 16 },     { "SeBackupPrivilege", 17 },
    { "SeRestorePrivilege", 18 },             { "SeShutdownPrivilege", 19 },
    { "SeDebugPrivilege", 20 },               { "SeAuditPrivilege", 21 },
    { "SeSystemEnvironmentPrivilege", 22 },   { "SeChangeNotifyPrivilege", 23 },
    { "SeRemoteShutdownPrivilege", 24 },      { "SeUndockPrivilege", 25 },
    { "SeManageVolumePrivilege", 28 },        { "SeImpersonatePrivilege", 29 },
    { "SeCreateGlobalPrivilege", 30 },        { "SeIncreaseWorkingSetPrivilege", 33 },
    { "SeTimeZonePrivilege", 34 },            { "SeCreateSymbolicLinkPrivilege", 35 },
};

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

static BOOL lookup_privilege(const WCHAR *wname, const char *aname, LUID *luid)
{
    for (unsigned i = 0; i < sizeof privileges / sizeof privileges[0]; i++) {
        const char *p = privileges[i].name;
        unsigned k = 0;
        for (;; k++) {
            int c = wname ? wname[k] : (unsigned char)aname[k];
            if (lower(c) != lower((unsigned char)p[k])) break;
            if (!c) { luid->LowPart = privileges[i].luid; luid->HighPart = 0; return TRUE; }
        }
    }
    SetLastError(ERROR_NO_SUCH_PRIVILEGE);
    return FALSE;
}

ADV BOOL LookupPrivilegeValueA(LPCSTR system, LPCSTR name, LUID *luid)
{
    (void)system;
    return lookup_privilege(NULL, name, luid);
}

ADV BOOL LookupPrivilegeValueW(LPCWSTR system, LPCWSTR name, LUID *luid)
{
    (void)system;
    return lookup_privilege(name, NULL, luid);
}

/* ---------------- access checks ---------------- */

ADV void MapGenericMask(PDWORD mask, const GENERIC_MAPPING *m)
{
    if (*mask & 0x80000000u) *mask |= m->GenericRead;
    if (*mask & 0x40000000u) *mask |= m->GenericWrite;
    if (*mask & 0x20000000u) *mask |= m->GenericExecute;
    if (*mask & 0x10000000u) *mask |= m->GenericAll;
    *mask &= 0x0FFFFFFFu;
}

ADV BOOL AccessCheck(LPVOID sd, HANDLE token, DWORD desired, const GENERIC_MAPPING *mapping,
                     LPVOID privileges_set, LPDWORD privileges_len, LPDWORD granted, PBOOL status)
{
    (void)sd; (void)token; (void)privileges_set;
    if (privileges_len && *privileges_len >= 8) memset(privileges_set, 0, 8);
    DWORD m = desired;
    if (mapping) MapGenericMask(&m, mapping);
    if (m & 0x02000000u) m = mapping ? (mapping->GenericAll & 0x0FFFFFFFu) : 0x1F01FF;   /* MAXIMUM_ALLOWED */
    *granted = m;
    *status = TRUE;
    return TRUE;
}

typedef struct {
    LPVOID pMultipleTrustee;
    int    MultipleTrusteeOperation, TrusteeForm, TrusteeType;
    LPWSTR ptstrName;
} TRUSTEE_W;

ADV void BuildTrusteeWithSidW(TRUSTEE_W *t, PSID sid)
{
    t->pMultipleTrustee = NULL;
    t->MultipleTrusteeOperation = 0;                  /* NO_MULTIPLE_TRUSTEE */
    t->TrusteeForm = 0;                               /* TRUSTEE_IS_SID */
    t->TrusteeType = 0;                               /* TRUSTEE_IS_UNKNOWN */
    t->ptstrName = (LPWSTR)sid;
}

ADV DWORD GetEffectiveRightsFromAclW(LPVOID acl, TRUSTEE_W *trustee, PDWORD rights)
{
    (void)acl; (void)trustee;
    *rights = 0x1F01FF;                               /* FILE_ALL_ACCESS: a NULL DACL grants everything */
    return ERROR_SUCCESS;
}

/* SECURITY_INFORMATION bits */
#define OWNER_SECURITY_INFORMATION 1
#define GROUP_SECURITY_INFORMATION 2
#define DACL_SECURITY_INFORMATION  4
#define SACL_SECURITY_INFORMATION  8

ADV DWORD GetNamedSecurityInfoW(LPCWSTR name, int type, DWORD info, PSID *owner, PSID *group,
                                LPVOID *dacl, LPVOID *sacl, LPVOID *sd_out)
{
    if (type == 1 /* SE_FILE_OBJECT */ && GetFileAttributesW(name) == INVALID_FILE_ATTRIBUTES)
        return ERROR_FILE_NOT_FOUND;
    /* self-relative descriptor: header, owner SID, group SID; DACL present but NULL */
    DWORD slen = 8 + 4u * sid_user.count;
    uint8_t *sd = LocalAlloc(0x40, 20 + 2 * slen);
    if (!sd) return ERROR_NOT_ENOUGH_MEMORY;
    sd[0] = 1;                                        /* revision */
    *(WORD *)(sd + 2) = 0x8000 | 0x0004;              /* SE_SELF_RELATIVE | SE_DACL_PRESENT */
    *(DWORD *)(sd + 4) = 20;                          /* owner */
    *(DWORD *)(sd + 8) = 20 + slen;                   /* group */
    put_sid(sd + 20, &sid_user);
    put_sid(sd + 20 + slen, &sid_user);
    if (owner) *owner = (info & OWNER_SECURITY_INFORMATION) ? (PSID)(sd + 20) : NULL;
    if (group) *group = (info & GROUP_SECURITY_INFORMATION) ? (PSID)(sd + 20 + slen) : NULL;
    if (dacl) *dacl = NULL;
    if (sacl) *sacl = NULL;
    if (sd_out) *sd_out = sd;
    else LocalFree(sd);
    return ERROR_SUCCESS;
}

/* name and domain of a SID, Windows-style buffer sizing (counts include the NUL) */
ADV BOOL LookupAccountSidW(LPCWSTR system, PSID sid, LPWSTR name, LPDWORD name_len,
                           LPWSTR domain, LPDWORD domain_len, int *use)
{
    (void)system;
    WCHAR nbuf[256], dbuf[256];
    int kind;
    if (sid_is(sid, &sid_user)) {
        DWORD n = GetEnvironmentVariableW(u"USERNAME", nbuf, 256);
        if (!n || n >= 256) memcpy(nbuf, u"user", 10);
        DWORD d = 256;
        if (!GetComputerNameW(dbuf, &d)) memcpy(dbuf, u"WINBRIDGE", 20);
        kind = 1;                                     /* SidTypeUser */
    } else if (sid_is(sid, &sid_everyone)) {
        memcpy(nbuf, u"Everyone", 18); dbuf[0] = 0; kind = 5;   /* SidTypeWellKnownGroup */
    } else if (sid_is(sid, &sid_users)) {
        memcpy(nbuf, u"Users", 12); memcpy(dbuf, u"BUILTIN", 16); kind = 4;  /* SidTypeAlias */
    } else if (sid_is(sid, &sid_authusers)) {
        memcpy(nbuf, u"Authenticated Users", 40); memcpy(dbuf, u"NT AUTHORITY", 26); kind = 5;
    } else {
        SetLastError(ERROR_NONE_MAPPED);
        return FALSE;
    }
    DWORD nl = (DWORD)wcslen(nbuf), dl = (DWORD)wcslen(dbuf);
    if (*name_len <= nl || *domain_len <= dl) {
        *name_len = nl + 1;
        *domain_len = dl + 1;
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    memcpy(name, nbuf, (nl + 1) * 2);
    memcpy(domain, dbuf, (dl + 1) * 2);
    *name_len = nl;
    *domain_len = dl;
    if (use) *use = kind;
    return TRUE;
}

/* ---------------- RtlGenRandom ---------------- */

static uint64_t rand64(void)
{
    static int have_rdrand = -1;
    if (have_rdrand < 0) {
        unsigned a, b, c, d;
        __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1), "c"(0));
        have_rdrand = (c >> 30) & 1;
    }
    for (int i = 0; have_rdrand && i < 10; i++) {
        uint64_t v;
        unsigned char ok;
        __asm__ volatile("rdrand %0; setc %1" : "=r"(v), "=qm"(ok));
        if (ok) return v;
    }
    /* no RDRAND: a splitmix64 stream seeded from the time stamp counter */
    static uint64_t state;
    unsigned lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    uint64_t z = __atomic_add_fetch(&state, 0x9E3779B97F4A7C15ull ^ ((uint64_t)hi << 32 | lo), __ATOMIC_RELAXED);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

ADV BOOLEAN SystemFunction036(PVOID buf, ULONG len)
{
    wb_crypto_random r = { buf, len };                  /* the host's getrandom (phase 8d) */
    if (NT_SUCCESS(NtWbUnixCall(WB_UNIX_CRYPTO, WB_CRYPTO_RANDOM, &r))) return TRUE;
    uint8_t *p = buf;
    while (len) {
        uint64_t v = rand64();
        ULONG n = len < 8 ? len : 8;
        memcpy(p, &v, n);
        p += n;
        len -= n;
    }
    return TRUE;
}

/* ---------------- impersonation ----------------
 * One user: impersonating a pipe client or reverting changes nothing. */

ADV BOOL ImpersonateNamedPipeClient(HANDLE pipe)
{
    if (!pipe || pipe == INVALID_HANDLE_VALUE) { SetLastError(ERROR_INVALID_HANDLE); return FALSE; }
    return TRUE;
}

ADV BOOL ImpersonateSelf(int level) { (void)level; return TRUE; }
ADV BOOL RevertToSelf(void) { return TRUE; }
