/* sandbox.c - the token, object security and service manager calls
 * Chromium delay-loads (phase 10). Its sandbox is off (--no-sandbox), but
 * the browser process still queries object security, checks group
 * membership and probes services. Same single-user model as security.c:
 * restricted tokens are plain tokens, security changes are accepted and
 * ignored, and the service manager has no services.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "wb/ntdllapi.h"
#include "wb/wintypes.h"

#define ADV __attribute__((used))

#define ERROR_SERVICE_DOES_NOT_EXIST 1060

__declspec(dllimport) void   SetLastError(DWORD);
__declspec(dllimport) HLOCAL LocalFree(HLOCAL);
__declspec(dllimport) BOOL   CloseHandle(HANDLE);
__declspec(dllimport) BOOL   CreateProcessW(LPCWSTR, LPWSTR, LPSECURITY_ATTRIBUTES, LPSECURITY_ATTRIBUTES, BOOL,
                                            DWORD, LPVOID, LPCWSTR, void *, void *);

DWORD GetNamedSecurityInfoW(LPCWSTR, int, DWORD, void **, void **, LPVOID *, LPVOID *, LPVOID *);
BOOL  DuplicateToken(HANDLE, int, HANDLE *);
BOOL  ConvertStringSidToSidW(LPCWSTR, void **);
BOOL  EqualSid(void *, void *);
BOOL  IsValidSid(void *);

ADV DWORD GetSecurityInfo(HANDLE h, int type, DWORD info, void **owner, void **group,
                          LPVOID *dacl, LPVOID *sacl, LPVOID *sd)
{
    if (!h) return ERROR_INVALID_HANDLE;
    (void)type;
    return GetNamedSecurityInfoW(u"", 0, info, owner, group, dacl, sacl, sd);
}

ADV DWORD SetSecurityInfo(HANDLE h, int type, DWORD info, void *owner, void *group, void *dacl, void *sacl)
{
    (void)type; (void)info; (void)owner; (void)group; (void)dacl; (void)sacl;
    return h ? ERROR_SUCCESS : ERROR_INVALID_HANDLE;
}

ADV DWORD SetNamedSecurityInfoW(LPWSTR name, int type, DWORD info, void *owner, void *group, void *dacl, void *sacl)
{
    (void)type; (void)info; (void)owner; (void)group; (void)dacl; (void)sacl;
    return name ? ERROR_SUCCESS : ERROR_INVALID_PARAMETER;
}

/* member of the user, Everyone, Users and Authenticated Users; never Administrators */
ADV BOOL CheckTokenMembership(HANDLE token, void *sid, BOOL *member)
{
    (void)token;
    if (!sid || !member || !IsValidSid(sid)) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    static const WCHAR *const groups[] = { u"S-1-5-21-1000-1000-1000-1001", u"S-1-1-0", u"S-1-5-32-545", u"S-1-5-11" };
    *member = FALSE;
    for (unsigned i = 0; i < sizeof groups / sizeof *groups && !*member; i++) {
        void *g;
        if (!ConvertStringSidToSidW(groups[i], &g)) continue;
        *member = EqualSid(g, sid);
        LocalFree(g);
    }
    return TRUE;
}

ADV BOOL CreateRestrictedToken(HANDLE token, DWORD flags, DWORD ndisable, void *disable, DWORD ndelete,
                               void *del, DWORD nrestrict, void *restrict_, HANDLE *out)
{
    (void)flags; (void)ndisable; (void)disable; (void)ndelete; (void)del; (void)nrestrict; (void)restrict_;
    return DuplicateToken(token, 2, out);
}

ADV BOOL DuplicateTokenEx(HANDLE token, DWORD access, void *sa, int level, int type, HANDLE *out)
{
    (void)access; (void)sa; (void)type;
    return DuplicateToken(token, level, out);
}

ADV BOOL SetThreadToken(HANDLE *thread, HANDLE token) { (void)thread; (void)token; return TRUE; }
ADV BOOL SetTokenInformation(HANDLE token, int cls, void *info, DWORD len)
{
    (void)cls; (void)info; (void)len;
    return token != NULL;
}
ADV BOOL ImpersonateAnonymousToken(HANDLE thread) { (void)thread; return TRUE; }

/* the token is ignored: every process runs as the one user */
ADV BOOL CreateProcessAsUserW(HANDLE token, LPCWSTR app, LPWSTR cmd, LPSECURITY_ATTRIBUTES pa,
                              LPSECURITY_ATTRIBUTES ta, BOOL inherit, DWORD flags, LPVOID env,
                              LPCWSTR dir, void *si, void *pi)
{
    (void)token;
    return CreateProcessW(app, cmd, pa, ta, inherit, flags, env, dir, si, pi);
}

ADV LONG RegDisablePredefinedCache(void) { return ERROR_SUCCESS; }

/* service control manager: opens, but holds no services */
ADV HANDLE OpenSCManagerW(LPCWSTR machine, LPCWSTR db, DWORD access)
{
    (void)machine; (void)db; (void)access;
    return (HANDLE)0x5C30;
}
ADV HANDLE OpenServiceW(HANDLE scm, LPCWSTR name, DWORD access)
{
    (void)scm; (void)name; (void)access;
    SetLastError(ERROR_SERVICE_DOES_NOT_EXIST);
    return NULL;
}
ADV BOOL QueryServiceStatus(HANDLE svc, void *status)
{
    (void)svc; (void)status;
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
}
ADV BOOL CloseServiceHandle(HANDLE h) { return h != NULL; }
