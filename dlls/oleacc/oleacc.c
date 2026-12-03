/* oleacc.c - Active Accessibility (MSAA). No assistive technology runs on
 * the host side yet, so no client ever asks a window for its IAccessible:
 * programs that answer WM_GETOBJECT get a refusal from LresultFromObject,
 * and the client functions find no accessible objects.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "wb/minidll.h"

/* WM_GETOBJECT answer for a server object: none, nobody can unmarshal it */
EXPORT LRESULT LresultFromObject(REFIID riid, WPARAM wp, IUnknown *obj)
{
    (void)riid; (void)wp;
    return obj ? (LRESULT)E_NOTIMPL : (LRESULT)E_INVALIDARG;
}

EXPORT HRESULT ObjectFromLresult(LRESULT r, REFIID riid, WPARAM wp, void **out)
{
    (void)r; (void)riid; (void)wp;
    if (!out) return E_POINTER;
    *out = NULL;
    return E_NOTIMPL;
}

EXPORT HRESULT AccessibleObjectFromWindow(HWND hwnd, DWORD id, REFIID riid, void **out)
{
    (void)hwnd; (void)id; (void)riid;
    if (!out) return E_POINTER;
    *out = NULL;
    return E_NOTIMPL;
}

EXPORT HRESULT CreateStdAccessibleObject(HWND hwnd, LONG id, REFIID riid, void **out)
{
    (void)hwnd; (void)id; (void)riid;
    if (!out) return E_POINTER;
    *out = NULL;
    return E_NOTIMPL;
}

EXPORT HRESULT AccessibleChildren(IUnknown *parent, LONG start, LONG count, void *children, LONG *got)
{
    (void)parent; (void)start; (void)count; (void)children;
    if (got) *got = 0;
    return E_NOTIMPL;
}

EXPORT HRESULT WindowFromAccessibleObject(IUnknown *obj, HWND *hwnd)
{
    (void)obj;
    if (!hwnd) return E_POINTER;
    *hwnd = NULL;
    return E_NOTIMPL;
}
