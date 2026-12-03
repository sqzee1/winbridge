/* shlwapi.c - shell light-weight utilities (phase 9a): the path helpers
 * programs use most and AssocQueryString, which finds no associations
 * (nothing is registered for file types under WinBridge).
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "wb/minidll.h"

IMPORT DWORD GetFileAttributesW(LPCWSTR);
IMPORT DWORD GetFileAttributesA(LPCSTR);

#define ERROR_NO_ASSOCIATION 1155
#define FILE_ATTRIBUTE_DIRECTORY 0x10

static int is_sep(WCHAR c) { return c == '\\' || c == '/'; }

/* ---------------- file name and extension ---------------- */

EXPORT LPWSTR PathFindFileNameW(LPCWSTR path)
{
    if (!path) return NULL;
    LPCWSTR last = path;
    for (LPCWSTR p = path; *p; p++)
        if ((is_sep(*p) || *p == ':') && p[1] && !is_sep(p[1])) last = p + 1;
    return (LPWSTR)last;
}

EXPORT LPSTR PathFindFileNameA(LPCSTR path)
{
    if (!path) return NULL;
    LPCSTR last = path;
    for (LPCSTR p = path; *p; p++)
        if ((is_sep((WCHAR)*p) || *p == ':') && p[1] && !is_sep((WCHAR)p[1])) last = p + 1;
    return (LPSTR)last;
}

/* the last '.' after the last separator or space, else the terminating NUL */
EXPORT LPWSTR PathFindExtensionW(LPCWSTR path)
{
    if (!path) return NULL;
    LPCWSTR dot = NULL, p = path;
    for (; *p; p++) {
        if (is_sep(*p) || *p == ' ') dot = NULL;
        else if (*p == '.') dot = p;
    }
    return (LPWSTR)(dot ? dot : p);
}

EXPORT LPSTR PathFindExtensionA(LPCSTR path)
{
    if (!path) return NULL;
    LPCSTR dot = NULL, p = path;
    for (; *p; p++) {
        if (is_sep((WCHAR)*p) || *p == ' ') dot = NULL;
        else if (*p == '.') dot = p;
    }
    return (LPSTR)(dot ? dot : p);
}

/* ---------------- tests ---------------- */

EXPORT BOOL PathFileExistsW(LPCWSTR path)
{
    return path && GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
}

EXPORT BOOL PathFileExistsA(LPCSTR path)
{
    return path && GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
}

EXPORT BOOL PathIsDirectoryW(LPCWSTR path)
{
    DWORD a = path ? GetFileAttributesW(path) : INVALID_FILE_ATTRIBUTES;
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

EXPORT BOOL PathIsRelativeW(LPCWSTR path)
{
    if (!path || !path[0]) return TRUE;
    if (is_sep(path[0])) return FALSE;
    return !(path[1] == ':');
}

/* ---------------- editing in place ---------------- */

EXPORT BOOL PathRemoveFileSpecW(LPWSTR path)
{
    if (!path || !path[0]) return FALSE;
    LPWSTR cut = NULL, p = path;
    if (is_sep(p[0]) && is_sep(p[1])) p += 2;                 /* UNC prefix */
    else if (p[0] && p[1] == ':') p += 2;
    LPWSTR start = p;
    for (; *p; p++) if (is_sep(*p)) cut = p;
    if (!cut) {
        if (*start == 0) return FALSE;
        *start = 0;
        return TRUE;
    }
    if (cut == start) {                                     /* "C:\" or "\" stays a root */
        if (cut[1] == 0) return FALSE;
        cut[1] = 0;
        return TRUE;
    }
    *cut = 0;
    return TRUE;
}

EXPORT void PathRemoveExtensionW(LPWSTR path)
{
    if (!path) return;
    LPWSTR e = PathFindExtensionW(path);
    *e = 0;
}

EXPORT LPWSTR PathAddBackslashW(LPWSTR path)
{
    if (!path) return NULL;
    size_t n = wcslen(path);
    if (n + 1 >= MAX_PATH) return NULL;
    if (n && !is_sep(path[n - 1])) { path[n++] = '\\'; path[n] = 0; }
    return path + n;
}

EXPORT BOOL PathAppendW(LPWSTR path, LPCWSTR more)
{
    if (!path || !more) return FALSE;
    while (is_sep(*more)) more++;
    size_t n = wcslen(path), m = wcslen(more);
    int need_sep = n && !is_sep(path[n - 1]);
    if (n + need_sep + m >= MAX_PATH) return FALSE;
    if (need_sep) path[n++] = '\\';
    memcpy(path + n, more, (m + 1) * sizeof(WCHAR));
    return TRUE;
}

EXPORT LPWSTR PathCombineW(LPWSTR out, LPCWSTR dir, LPCWSTR file)
{
    WCHAR tmp[MAX_PATH];
    if (!out) return NULL;
    if (!dir && !file) { out[0] = 0; return NULL; }
    if (file && !PathIsRelativeW(file)) {
        size_t m = wcslen(file);
        if (m >= MAX_PATH) { out[0] = 0; return NULL; }
        memcpy(tmp, file, (m + 1) * sizeof(WCHAR));
    } else {
        size_t n = dir ? wcslen(dir) : 0;
        if (n >= MAX_PATH) { out[0] = 0; return NULL; }
        if (dir) memcpy(tmp, dir, (n + 1) * sizeof(WCHAR));
        else tmp[0] = 0;
        if (file && file[0] && !PathAppendW(tmp, file)) { out[0] = 0; return NULL; }
    }
    memcpy(out, tmp, (wcslen(tmp) + 1) * sizeof(WCHAR));
    return out;
}

/* ---------------- associations ---------------- */

EXPORT HRESULT AssocQueryStringW(DWORD flags, int str, LPCWSTR assoc, LPCWSTR extra, LPWSTR out, DWORD *out_len)
{
    (void)flags; (void)str; (void)extra; (void)out;
    if (!assoc || !out_len) return E_INVALIDARG;
    return HRESULT_FROM_WIN32(ERROR_NO_ASSOCIATION);
}

EXPORT HRESULT AssocQueryStringA(DWORD flags, int str, LPCSTR assoc, LPCSTR extra, LPSTR out, DWORD *out_len)
{
    (void)flags; (void)str; (void)extra; (void)out;
    if (!assoc || !out_len) return E_INVALIDARG;
    return HRESULT_FROM_WIN32(ERROR_NO_ASSOCIATION);
}

/* ---------------- PathMatchSpecW (phase 10) ---------------- */

static WCHAR spec_up(WCHAR c) { return c >= 'a' && c <= 'z' ? (WCHAR)(c - 32) : c; }

/* one pattern [p, pe) against name: '*' any run, '?' one character */
static BOOL spec_one(const WCHAR *p, const WCHAR *pe, const WCHAR *n)
{
    while (p < pe) {
        if (*p == '*') {
            while (p < pe && *p == '*') p++;
            if (p == pe) return TRUE;
            for (; *n; n++) if (spec_one(p, pe, n)) return TRUE;
            return FALSE;
        }
        if (!*n) return FALSE;
        if (*p != '?' && spec_up(*p) != spec_up(*n)) return FALSE;
        p++; n++;
    }
    return !*n;
}

/* the file name part of path against "pat1;pat2;..."; "*.*" matches everything */
EXPORT BOOL PathMatchSpecW(LPCWSTR path, LPCWSTR spec)
{
    if (!path || !spec) return FALSE;
    const WCHAR *name = path;
    for (const WCHAR *s = path; *s; s++) if (*s == '\\' || *s == '/' || *s == ':') name = s + 1;
    while (*spec) {
        while (*spec == ' ' || *spec == ';') spec++;
        const WCHAR *e = spec;
        while (*e && *e != ';') e++;
        const WCHAR *t = e;
        while (t > spec && t[-1] == ' ') t--;
        if (t - spec == 3 && spec[0] == '*' && spec[1] == '.' && spec[2] == '*') return TRUE;
        if (t > spec && spec_one(spec, t, name)) return TRUE;
        spec = e;
    }
    return FALSE;
}
