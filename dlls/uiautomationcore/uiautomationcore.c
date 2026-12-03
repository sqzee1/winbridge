/* uiautomationcore.c - UI Automation, provider side. No UIA client runs on
 * the host side yet: events go nowhere, WM_GETOBJECT for UiaRootObjectId
 * is answered with 0 (no provider) and the reserved values are the two
 * singletons programs compare against.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "wb/minidll.h"

/* the reserved "not supported" and "mixed attribute" singletons */
static HRESULT r_qi(IUnknown *self, REFIID riid, void **out)
{
    static const IID iunknown = OLE_IID(0);
    if (!out) return E_POINTER;
    if (riid && guid_eq(riid, &iunknown)) { *out = self; return S_OK; }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG r_addref(IUnknown *self) { (void)self; return 2; }
static ULONG r_release(IUnknown *self) { (void)self; return 1; }
static const IUnknownVtbl reserved_vtbl = { r_qi, r_addref, r_release };
static IUnknown not_supported = { &reserved_vtbl }, mixed_attribute = { &reserved_vtbl };

EXPORT HRESULT UiaGetReservedNotSupportedValue(IUnknown **out)
{
    if (!out) return E_INVALIDARG;
    *out = &not_supported;
    return S_OK;
}

EXPORT HRESULT UiaGetReservedMixedAttributeValue(IUnknown **out)
{
    if (!out) return E_INVALIDARG;
    *out = &mixed_attribute;
    return S_OK;
}

EXPORT BOOL UiaClientsAreListening(void) { return FALSE; }

EXPORT LRESULT UiaReturnRawElementProvider(HWND hwnd, WPARAM wp, LPARAM lp, IUnknown *provider)
{
    (void)hwnd; (void)wp; (void)lp; (void)provider;
    return 0;
}

EXPORT HRESULT UiaHostProviderFromHwnd(HWND hwnd, IUnknown **out)
{
    (void)hwnd;
    if (!out) return E_INVALIDARG;
    *out = NULL;
    return E_NOTIMPL;
}

EXPORT HRESULT UiaRaiseAutomationEvent(IUnknown *provider, int id)
{ (void)provider; (void)id; return S_OK; }

EXPORT HRESULT UiaRaiseAutomationPropertyChangedEvent(IUnknown *provider, int id, const void *old, const void *now)   /* VARIANTs, by reference on x64 */
{ (void)provider; (void)id; (void)old; (void)now; return S_OK; }

EXPORT HRESULT UiaRaiseStructureChangedEvent(IUnknown *provider, int type, int *runtime_id, int len)
{ (void)provider; (void)type; (void)runtime_id; (void)len; return S_OK; }

EXPORT HRESULT UiaRaiseNotificationEvent(IUnknown *provider, int kind, int processing, void *display, void *activity)
{ (void)provider; (void)kind; (void)processing; (void)display; (void)activity; return S_OK; }

EXPORT HRESULT UiaDisconnectProvider(IUnknown *provider) { (void)provider; return S_OK; }
EXPORT HRESULT UiaDisconnectAllProviders(void) { return S_OK; }
