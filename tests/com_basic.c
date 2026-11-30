/* com_basic.c - phase 8e: HSTRING, RoInitialize and the activation miss,
 * restricted error info, GUID strings, apartments, the free-threaded
 * marshaler, cross-thread interface streams, PropVariantClear and the
 * rpcrt4 UUID helpers.
 * Output must match tests/expected/com_basic.out.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define COBJMACROS
#include <windows.h>
#include <objbase.h>
#include <propidl.h>
#include <winstring.h>
#include <roapi.h>
#include <rpc.h>
#include "testlib.h"

TESTLIB_CRT
int memcmp(const void *a, const void *b, size_t n)
{
    const unsigned char *p = a, *q = b;
    for (; n; n--, p++, q++) if (*p != *q) return *p < *q ? -1 : 1;
    return 0;
}

static const IID t_IID_IUnknown = { 0x00000000, 0x0000, 0x0000, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } };
static const IID t_IID_IMarshal = { 0x00000003, 0x0000, 0x0000, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } };

/* roerrorapi.h is not in every mingw */
HRESULT WINAPI SetRestrictedErrorInfo(IUnknown *info);
HRESULT WINAPI GetRestrictedErrorInfo(IUnknown **info);
BOOL WINAPI RoOriginateError(HRESULT hr, HSTRING msg);

#ifndef E_BOUNDS
#define E_BOUNDS ((HRESULT)0x8000000BL)
#endif

static int w_eq(const WCHAR *a, const WCHAR *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }
static int a_eq(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }

/* ---------------- a tiny object that aggregates the FTM ---------------- */

typedef struct { IUnknown iface; LONG refs; IUnknown *ftm; } obj;

static HRESULT STDMETHODCALLTYPE o_qi(IUnknown *u, REFIID iid, void **out)
{
    obj *o = (obj *)u;
    if (IsEqualGUID(iid, &t_IID_IUnknown)) { *out = u; IUnknown_AddRef(u); return S_OK; }
    if (IsEqualGUID(iid, &t_IID_IMarshal)) return IUnknown_QueryInterface(o->ftm, iid, out);
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE o_addref(IUnknown *u) { return (ULONG)InterlockedIncrement(&((obj *)u)->refs); }
static ULONG STDMETHODCALLTYPE o_release(IUnknown *u)
{
    obj *o = (obj *)u;
    LONG r = InterlockedDecrement(&o->refs);
    if (!r && o->ftm) { IUnknown *f = o->ftm; o->ftm = NULL; IUnknown_Release(f); }
    return (ULONG)r;
}
static IUnknownVtbl o_vtbl = { o_qi, o_addref, o_release };
static obj the_obj = { { &o_vtbl }, 1, NULL };

/* ---------------- HSTRING ---------------- */

static void test_hstring(void)
{
    HSTRING a = NULL, b = NULL, c = NULL, d = NULL;
    HRESULT hr = WindowsCreateString(L"Hello", 5, &a);
    UINT32 len = 0;
    const WCHAR *raw = WindowsGetStringRawBuffer(a, &len);
    t_check(hr == S_OK && len == 5 && w_eq(raw, L"Hello"), "WindowsCreateString", (ULONG)hr);

    hr = WindowsCreateString(NULL, 0, &b);
    t_check(hr == S_OK && b == NULL && WindowsIsStringEmpty(b), "empty string is NULL", (ULONG)hr);
    raw = WindowsGetStringRawBuffer(NULL, &len);
    t_check(raw && raw[0] == 0 && len == 0, "raw buffer of NULL is \"\"", len);

    HSTRING_HEADER hdr;
    HSTRING ref = NULL;
    hr = WindowsCreateStringReference(L", World", 7, &hdr, &ref);
    t_check(hr == S_OK && WindowsGetStringLen(ref) == 7, "WindowsCreateStringReference", (ULONG)hr);

    hr = WindowsConcatString(a, ref, &c);
    raw = WindowsGetStringRawBuffer(c, &len);
    t_check(hr == S_OK && len == 12 && w_eq(raw, L"Hello, World"), "WindowsConcatString", (ULONG)hr);

    hr = WindowsDuplicateString(ref, &d);
    t_check(hr == S_OK && d != ref && w_eq(WindowsGetStringRawBuffer(d, NULL), L", World"),
            "duplicate of a reference copies", (ULONG)hr);
    WindowsDeleteString(d);
    hr = WindowsDuplicateString(c, &d);
    t_check(hr == S_OK && d == c, "duplicate of a string shares it", (ULONG)hr);
    WindowsDeleteString(d);

    INT32 cmp = 99;
    hr = WindowsCompareStringOrdinal(a, c, &cmp);
    t_check(hr == S_OK && cmp == -1, "WindowsCompareStringOrdinal less", (ULONG)cmp);
    hr = WindowsCompareStringOrdinal(c, c, &cmp);
    t_check(hr == S_OK && cmp == 0, "WindowsCompareStringOrdinal equal", (ULONG)cmp);
    hr = WindowsCompareStringOrdinal(NULL, NULL, &cmp);
    t_check(hr == S_OK && cmp == 0, "WindowsCompareStringOrdinal NULL NULL", (ULONG)cmp);

    HSTRING s = NULL;
    hr = WindowsSubstring(c, 7, &s);
    t_check(hr == S_OK && w_eq(WindowsGetStringRawBuffer(s, NULL), L"World"), "WindowsSubstring", (ULONG)hr);
    WindowsDeleteString(s);
    hr = WindowsSubstringWithSpecifiedLength(c, 0, 4, &s);
    t_check(hr == S_OK && w_eq(WindowsGetStringRawBuffer(s, NULL), L"Hell"), "WindowsSubstringWithSpecifiedLength",
            (ULONG)hr);
    WindowsDeleteString(s);
    hr = WindowsSubstring(c, 13, &s);
    t_check(hr == E_BOUNDS, "WindowsSubstring past the end", (ULONG)hr);

    BOOL nul = TRUE;
    hr = WindowsStringHasEmbeddedNull(c, &nul);
    t_check(hr == S_OK && !nul, "WindowsStringHasEmbeddedNull", (ULONG)hr);

    WCHAR *buf = NULL;
    HSTRING_BUFFER hb = NULL;
    hr = WindowsPreallocateStringBuffer(3, &buf, &hb);
    t_check(hr == S_OK && buf, "WindowsPreallocateStringBuffer", (ULONG)hr);
    buf[0] = 'a'; buf[1] = 'b'; buf[2] = 'c';
    hr = WindowsPromoteStringBuffer(hb, &s);
    t_check(hr == S_OK && w_eq(WindowsGetStringRawBuffer(s, NULL), L"abc"), "WindowsPromoteStringBuffer", (ULONG)hr);
    WindowsDeleteString(s);

    WindowsDeleteString(a);
    WindowsDeleteString(c);
}

/* ---------------- WinRT runtime ---------------- */

static void test_ro(void)
{
    HSTRING cls = NULL;
    WindowsCreateString(L"Windows.Foundation.WinBridgeMissing", 35, &cls);
    IUnknown *f = (IUnknown *)1;
    HRESULT hr = RoGetActivationFactory(cls, &t_IID_IUnknown, (void **)&f);
    t_check(hr == CO_E_NOTINITIALIZED && f == NULL, "RoGetActivationFactory before RoInitialize", (ULONG)hr);

    hr = RoInitialize(RO_INIT_MULTITHREADED);
    t_check(hr == S_OK, "RoInitialize MTA", (ULONG)hr);
    hr = RoInitialize(RO_INIT_MULTITHREADED);
    t_check(hr == S_FALSE, "RoInitialize again is S_FALSE", (ULONG)hr);
    RoUninitialize();

    APTTYPE t = 99;
    APTTYPEQUALIFIER q = 99;
    hr = CoGetApartmentType(&t, &q);
    t_check(hr == S_OK && t == APTTYPE_MTA, "CoGetApartmentType MTA", (ULONG)t);

    hr = RoGetActivationFactory(cls, &t_IID_IUnknown, (void **)&f);
    t_check(hr == REGDB_E_CLASSNOTREG && f == NULL, "unknown class is REGDB_E_CLASSNOTREG", (ULONG)hr);
    IInspectable *inst = (IInspectable *)1;
    hr = RoActivateInstance(cls, &inst);
    t_check(hr == REGDB_E_CLASSNOTREG, "RoActivateInstance unknown class", (ULONG)hr);
    WindowsDeleteString(cls);

    t_check(RoOriginateError(E_FAIL, NULL) == TRUE, "RoOriginateError(E_FAIL) is TRUE", 0);
    t_check(RoOriginateError(S_OK, NULL) == FALSE, "RoOriginateError(S_OK) is FALSE", 0);
    IUnknown *e = NULL;
    GetRestrictedErrorInfo(&e);                         /* drop what RoOriginateError left */
    if (e) IUnknown_Release(e);
    e = (IUnknown *)1;
    hr = GetRestrictedErrorInfo(&e);
    t_check(hr == S_FALSE && e == NULL, "GetRestrictedErrorInfo empty is S_FALSE", (ULONG)hr);
}

/* ---------------- GUIDs, FTM, streams ---------------- */

static const GUID g_test = { 0x12345678, 0x9abc, 0xdef0, { 0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef } };

static void test_guid(void)
{
    CLSID c;
    HRESULT hr = CLSIDFromString(L"{12345678-9ABC-DEF0-0123-456789ABCDEF}", &c);
    t_check(hr == S_OK && IsEqualGUID(&c, &g_test), "CLSIDFromString", (ULONG)hr);
    hr = CLSIDFromString(L"{12345678-9ABC-DEF0-0123-456789ABCDEZ}", &c);
    t_check(hr == CO_E_CLASSSTRING, "CLSIDFromString bad digit", (ULONG)hr);
    LPOLESTR s = NULL;
    hr = StringFromCLSID(&g_test, &s);
    t_check(hr == S_OK && w_eq(s, L"{12345678-9ABC-DEF0-0123-456789ABCDEF}"), "StringFromCLSID", (ULONG)hr);
    CoTaskMemFree(s);
    IID i;
    hr = IIDFromString(L"{00000000-0000-0000-C000-000000000046}", &i);
    t_check(hr == S_OK && IsEqualGUID(&i, &t_IID_IUnknown), "IIDFromString IUnknown", (ULONG)hr);
}

static IStream *g_stream;
static IUnknown *g_unmarshaled;
static HRESULT g_thread_hr;

static DWORD WINAPI unmarshal_thread(void *arg)
{
    (void)arg;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    g_thread_hr = CoGetInterfaceAndReleaseStream(g_stream, &t_IID_IUnknown, (void **)&g_unmarshaled);
    CoUninitialize();
    return 0;
}

static void test_marshal(void)
{
    HRESULT hr = CoCreateFreeThreadedMarshaler(&the_obj.iface, &the_obj.ftm);
    t_check(hr == S_OK && the_obj.ftm, "CoCreateFreeThreadedMarshaler", (ULONG)hr);
    IUnknown *m = NULL;
    hr = IUnknown_QueryInterface(&the_obj.iface, &t_IID_IMarshal, (void **)&m);
    t_check(hr == S_OK && m, "FTM gives IMarshal", (ULONG)hr);
    if (m) IUnknown_Release(m);

    hr = CoMarshalInterThreadInterfaceInStream(&t_IID_IUnknown, &the_obj.iface, &g_stream);
    t_check(hr == S_OK && g_stream, "CoMarshalInterThreadInterfaceInStream", (ULONG)hr);
    HANDLE th = CreateThread(NULL, 0, unmarshal_thread, NULL, 0, NULL);
    WaitForSingleObject(th, INFINITE);
    CloseHandle(th);
    t_check(g_thread_hr == S_OK && g_unmarshaled == &the_obj.iface, "stream gives the same pointer on another thread",
            (ULONG)g_thread_hr);
    if (g_unmarshaled) IUnknown_Release(g_unmarshaled);
}

static void test_propvariant(void)
{
    PROPVARIANT pv;
    memset(&pv, 0, sizeof pv);
    pv.vt = VT_LPWSTR;
    pv.pwszVal = CoTaskMemAlloc(8);
    pv.pwszVal[0] = 'x'; pv.pwszVal[1] = 0;
    HRESULT hr = PropVariantClear(&pv);
    t_check(hr == S_OK && pv.vt == VT_EMPTY, "PropVariantClear VT_LPWSTR", (ULONG)hr);
    pv.vt = VT_I4;
    pv.lVal = 5;
    hr = PropVariantClear(&pv);
    t_check(hr == S_OK && pv.vt == VT_EMPTY, "PropVariantClear VT_I4", (ULONG)hr);
}

/* ---------------- rpcrt4 ---------------- */

static void test_uuid(void)
{
    UUID u, v;
    RPC_STATUS st = UuidCreate(&u);
    t_check(st == RPC_S_OK && (u.Data3 >> 12) == 4 && (u.Data4[0] & 0xC0) == 0x80, "UuidCreate version 4",
            (ULONG)st);
    RPC_CSTR s = NULL;
    st = UuidToStringA(&u, &s);
    t_check(st == RPC_S_OK && t_strlen((char *)s) == 36 && s[8] == '-', "UuidToStringA", (ULONG)st);
    st = UuidFromStringA(s, &v);
    t_check(st == RPC_S_OK && IsEqualGUID(&u, &v), "UuidFromStringA round trip", (ULONG)st);
    RpcStringFreeA(&s);
    t_check(s == NULL, "RpcStringFreeA clears the pointer", 0);

    st = UuidToStringA((UUID *)&g_test, &s);
    t_check(st == RPC_S_OK && a_eq((char *)s, "12345678-9abc-def0-0123-456789abcdef"), "UuidToStringA lowercase",
            (ULONG)st);
    RpcStringFreeA(&s);
    st = UuidFromStringA((RPC_CSTR)"12345678-9abc-def0-0123-456789abcdeg", &v);
    t_check(st == RPC_S_INVALID_STRING_UUID, "UuidFromStringA bad digit", (ULONG)st);

    UuidCreateNil(&v);
    t_check(UuidIsNil(&v, &st) && st == RPC_S_OK, "UuidCreateNil / UuidIsNil", 0);
    t_check(UuidCompare(&v, (UUID *)&g_test, &st) == -1, "UuidCompare nil < guid", 0);
    t_check(UuidEqual(&u, &u, &st), "UuidEqual", 0);
}

void start(void)
{
    test_hstring();
    test_ro();
    test_guid();
    test_marshal();
    test_propvariant();
    test_uuid();
    CoUninitialize();
    t_out(t_failures ? "com_basic: FAILED\n" : "com_basic: all passed\n");
    ExitProcess(t_failures != 0);
}
