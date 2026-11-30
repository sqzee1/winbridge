/* combase.c - the Windows Runtime base (phase 8e): HSTRING, apartment
 * entry points (RoInitialize), activation factories and restricted error
 * info.
 *
 * There is no WinRT class catalog: RoGetActivationFactory finds only
 * factories the process itself registered with RoRegisterActivationFactories,
 * and answers REGDB_E_CLASSNOTREG for everything else, which is what a
 * Windows build without that component says. Programs that probe WinRT
 * (Chromium, Electron, Qt) take their Win32 path on that answer.
 *
 * Classic COM lives in ole32; combase forwards the Co* names to it so
 * programs that look them up in combase find them.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "wb/minidll.h"

typedef uint32_t UINT32;
typedef int32_t INT32;
typedef uint64_t UINT64;
#ifndef FAILED
#define FAILED(hr) ((HRESULT)(hr) < 0)
#endif

IMPORT DWORD  TlsAlloc(void);
IMPORT LPVOID TlsGetValue(DWORD);
IMPORT BOOL   TlsSetValue(DWORD, LPVOID);
IMPORT DWORD  GetCurrentThreadId(void);
IMPORT HRESULT CoInitializeEx(LPVOID, DWORD);
IMPORT void    CoUninitialize(void);
IMPORT HRESULT CoGetApartmentType(int *, int *);

#define E_BOUNDS_            ((HRESULT)0x8000000B)
#define E_OUTOFMEMORY_       ((HRESULT)0x8007000E)
#define E_ILLEGAL_METHOD_CALL_ ((HRESULT)0x8000000E)
#define REGDB_E_CLASSNOTREG  ((HRESULT)0x80040154)
#define CO_E_NOTINITIALIZED  ((HRESULT)0x800401F0)

/* ---------------- HSTRING ---------------- */

enum { HS_REFERENCE = 1, HS_BUFFER = 2 };

typedef struct {               /* fits the 24 bytes of HSTRING_HEADER for references */
    DWORD        flags;
    UINT32       len;
    const WCHAR *buf;
    LONG         refs;
    DWORD        pad;
} hstr;
typedef hstr *HSTRING;
typedef struct { BYTE reserved[24]; } HSTRING_HEADER;

static const WCHAR empty_string[1];

static HSTRING hs_alloc(UINT32 len, WCHAR **text)
{
    hstr *h = heap_alloc(sizeof *h + ((SIZE_T)len + 1) * sizeof(WCHAR));
    if (!h) return NULL;
    WCHAR *t = (WCHAR *)(h + 1);
    h->flags = 0;
    h->len = len;
    h->buf = t;
    h->refs = 1;
    h->pad = 0;
    t[len] = 0;
    *text = t;
    return h;
}

EXPORT HRESULT WindowsCreateString(const WCHAR *src, UINT32 len, HSTRING *out)
{
    if (!out) return E_INVALIDARG;
    *out = NULL;
    if (!len) return S_OK;
    if (!src) return E_POINTER;
    WCHAR *t;
    HSTRING h = hs_alloc(len, &t);
    if (!h) return E_OUTOFMEMORY_;
    memcpy(t, src, (SIZE_T)len * sizeof(WCHAR));
    *out = h;
    return S_OK;
}

EXPORT HRESULT WindowsCreateStringReference(const WCHAR *src, UINT32 len, HSTRING_HEADER *header, HSTRING *out)
{
    if (!out || !header) return E_INVALIDARG;
    *out = NULL;
    if (!len) return S_OK;
    if (!src) return E_POINTER;
    if (src[len]) return E_INVALIDARG;                   /* must be NUL-terminated at len */
    hstr *h = (hstr *)header;
    h->flags = HS_REFERENCE;
    h->len = len;
    h->buf = src;
    h->refs = 0;
    h->pad = 0;
    *out = h;
    return S_OK;
}

EXPORT HRESULT WindowsDeleteString(HSTRING s)
{
    if (!s || (s->flags & HS_REFERENCE)) return S_OK;
    if (!__atomic_sub_fetch(&s->refs, 1, __ATOMIC_ACQ_REL)) heap_free(s);
    return S_OK;
}

EXPORT HRESULT WindowsDuplicateString(HSTRING s, HSTRING *out)
{
    if (!out) return E_INVALIDARG;
    if (!s) { *out = NULL; return S_OK; }
    if (s->flags & HS_REFERENCE) return WindowsCreateString(s->buf, s->len, out);
    __atomic_add_fetch(&s->refs, 1, __ATOMIC_ACQ_REL);
    *out = s;
    return S_OK;
}

EXPORT UINT32 WindowsGetStringLen(HSTRING s) { return s ? s->len : 0; }

EXPORT const WCHAR *WindowsGetStringRawBuffer(HSTRING s, UINT32 *len)
{
    if (len) *len = s ? s->len : 0;
    return s ? s->buf : empty_string;
}

EXPORT BOOL WindowsIsStringEmpty(HSTRING s) { return !s || !s->len; }

EXPORT HRESULT WindowsStringHasEmbeddedNull(HSTRING s, BOOL *out)
{
    if (!out) return E_INVALIDARG;
    *out = FALSE;
    for (UINT32 i = 0; s && i < s->len; i++) if (!s->buf[i]) { *out = TRUE; break; }
    return S_OK;
}

EXPORT HRESULT WindowsCompareStringOrdinal(HSTRING a, HSTRING b, INT32 *out)
{
    if (!out) return E_INVALIDARG;
    UINT32 la = a ? a->len : 0, lb = b ? b->len : 0, n = la < lb ? la : lb;
    for (UINT32 i = 0; i < n; i++)
        if (a->buf[i] != b->buf[i]) { *out = a->buf[i] < b->buf[i] ? -1 : 1; return S_OK; }
    *out = la == lb ? 0 : la < lb ? -1 : 1;
    return S_OK;
}

EXPORT HRESULT WindowsConcatString(HSTRING a, HSTRING b, HSTRING *out)
{
    if (!out) return E_INVALIDARG;
    UINT32 la = a ? a->len : 0, lb = b ? b->len : 0;
    if (!la) return WindowsDuplicateString(b, out);
    if (!lb) return WindowsDuplicateString(a, out);
    if (la + lb < la) return E_OUTOFMEMORY_;
    WCHAR *t;
    HSTRING h = hs_alloc(la + lb, &t);
    if (!h) { *out = NULL; return E_OUTOFMEMORY_; }
    memcpy(t, a->buf, (SIZE_T)la * 2);
    memcpy(t + la, b->buf, (SIZE_T)lb * 2);
    *out = h;
    return S_OK;
}

EXPORT HRESULT WindowsSubstringWithSpecifiedLength(HSTRING s, UINT32 start, UINT32 len, HSTRING *out)
{
    if (!out) return E_INVALIDARG;
    *out = NULL;
    UINT32 n = s ? s->len : 0;
    if (start > n || len > n - start) return E_BOUNDS_;
    return WindowsCreateString(len ? s->buf + start : NULL, len, out);
}

EXPORT HRESULT WindowsSubstring(HSTRING s, UINT32 start, HSTRING *out)
{
    UINT32 n = s ? s->len : 0;
    if (start > n) { if (out) *out = NULL; return out ? E_BOUNDS_ : E_INVALIDARG; }
    return WindowsSubstringWithSpecifiedLength(s, start, n - start, out);
}

EXPORT HRESULT WindowsPreallocateStringBuffer(UINT32 len, WCHAR **text, HSTRING *buffer)
{
    if (!text || !buffer) return E_POINTER;
    *text = NULL;
    *buffer = NULL;
    if (!len) { *text = (WCHAR *)empty_string; return S_OK; }
    HSTRING h = hs_alloc(len, text);
    if (!h) return E_OUTOFMEMORY_;
    h->flags = HS_BUFFER;
    *buffer = h;
    return S_OK;
}

EXPORT HRESULT WindowsPromoteStringBuffer(HSTRING buffer, HSTRING *out)
{
    if (!out) return E_POINTER;
    *out = NULL;
    if (!buffer) return S_OK;
    if (!(buffer->flags & HS_BUFFER) || buffer->buf[buffer->len]) return E_INVALIDARG;
    buffer->flags = 0;
    *out = buffer;
    return S_OK;
}

EXPORT HRESULT WindowsDeleteStringBuffer(HSTRING buffer)
{
    if (!buffer) return S_OK;
    if (!(buffer->flags & HS_BUFFER)) return E_INVALIDARG;
    heap_free(buffer);
    return S_OK;
}

static int is_space(WCHAR c) { return c == ' ' || (c >= 9 && c <= 13) || c == 0xA0 || c == 0x3000; }

EXPORT HRESULT WindowsTrimStringStart(HSTRING s, HSTRING trim, HSTRING *out)
{
    (void)trim;
    if (!out) return E_INVALIDARG;
    UINT32 n = s ? s->len : 0, i = 0;
    while (i < n && is_space(s->buf[i])) i++;
    return WindowsSubstring(s, i, out);
}

EXPORT HRESULT WindowsTrimStringEnd(HSTRING s, HSTRING trim, HSTRING *out)
{
    (void)trim;
    if (!out) return E_INVALIDARG;
    UINT32 n = s ? s->len : 0;
    while (n && is_space(s->buf[n - 1])) n--;
    return WindowsSubstringWithSpecifiedLength(s, 0, n, out);
}

/* ---------------- apartments ---------------- */

EXPORT HRESULT RoInitialize(int type)
{
    if (type != 0 && type != 1) return E_INVALIDARG;
    return CoInitializeEx(NULL, type == 0 ? 0x2 /* APARTMENTTHREADED */ : 0x0 /* MULTITHREADED */);
}

EXPORT void RoUninitialize(void) { CoUninitialize(); }

static int initialized(int *type)
{
    int t, q;
    if (CoGetApartmentType(&t, &q) != S_OK) return 0;
    if (type) *type = t;
    return 1;
}

EXPORT HRESULT RoGetApartmentIdentifier(UINT64 *id)
{
    if (!id) return E_POINTER;
    int t;
    if (!initialized(&t)) { *id = 0; return CO_E_NOTINITIALIZED; }
    *id = t == 1 ? 1 : 0x100000000ull | GetCurrentThreadId();   /* one MTA, one id per STA thread */
    return S_OK;
}

typedef struct shutdown_reg { struct shutdown_reg *next; IUnknown *cb; } shutdown_reg;
static shutdown_reg *shutdowns;
static RTL_SRWLOCK lock;

EXPORT HRESULT RoRegisterForApartmentShutdown(IUnknown *cb, UINT64 *id, void **cookie)
{
    if (!cb || !id || !cookie) return E_INVALIDARG;
    HRESULT hr = RoGetApartmentIdentifier(id);
    if (FAILED(hr)) return hr;
    shutdown_reg *r = heap_alloc(sizeof *r);
    if (!r) return E_OUTOFMEMORY_;
    cb->lpVtbl->AddRef(cb);
    r->cb = cb;
    RtlAcquireSRWLockExclusive(&lock);
    r->next = shutdowns;
    shutdowns = r;
    RtlReleaseSRWLockExclusive(&lock);
    *cookie = r;
    return S_OK;
}

EXPORT HRESULT RoUnregisterForApartmentShutdown(void *cookie)
{
    shutdown_reg *hit = NULL;
    RtlAcquireSRWLockExclusive(&lock);
    for (shutdown_reg **p = &shutdowns; *p; p = &(*p)->next)
        if (*p == cookie) { hit = *p; *p = hit->next; break; }
    RtlReleaseSRWLockExclusive(&lock);
    if (!hit) return E_INVALIDARG;
    hit->cb->lpVtbl->Release(hit->cb);
    heap_free(hit);
    return S_OK;
}

/* ---------------- activation ---------------- */

typedef HRESULT (*get_factory_fn)(HSTRING, IUnknown **);

typedef struct factory_reg {
    struct factory_reg *next;
    UINT32 n;
    HSTRING *ids;
    get_factory_fn *fns;
} factory_reg;
static factory_reg *factories;

static const IID IID_IActivationFactory = { 0x00000035, 0, 0, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } };

EXPORT HRESULT RoRegisterActivationFactories(HSTRING *ids, get_factory_fn *fns, UINT32 n, void **cookie)
{
    if (!ids || !fns || !n || !cookie) return E_INVALIDARG;
    factory_reg *r = heap_zalloc(sizeof *r + n * (sizeof(HSTRING) + sizeof(get_factory_fn)));
    if (!r) return E_OUTOFMEMORY_;
    r->n = n;
    r->ids = (HSTRING *)(r + 1);
    r->fns = (get_factory_fn *)(r->ids + n);
    for (UINT32 i = 0; i < n; i++) {
        if (FAILED(WindowsDuplicateString(ids[i], &r->ids[i]))) {
            while (i--) WindowsDeleteString(r->ids[i]);
            heap_free(r);
            return E_OUTOFMEMORY_;
        }
        r->fns[i] = fns[i];
    }
    RtlAcquireSRWLockExclusive(&lock);
    r->next = factories;
    factories = r;
    RtlReleaseSRWLockExclusive(&lock);
    *cookie = r;
    return S_OK;
}

EXPORT void RoRevokeActivationFactories(void *cookie)
{
    factory_reg *hit = NULL;
    RtlAcquireSRWLockExclusive(&lock);
    for (factory_reg **p = &factories; *p; p = &(*p)->next)
        if (*p == cookie) { hit = *p; *p = hit->next; break; }
    RtlReleaseSRWLockExclusive(&lock);
    if (!hit) return;
    for (UINT32 i = 0; i < hit->n; i++) WindowsDeleteString(hit->ids[i]);
    heap_free(hit);
}

static get_factory_fn find_factory(HSTRING id)
{
    get_factory_fn fn = NULL;
    RtlAcquireSRWLockExclusive(&lock);
    for (factory_reg *r = factories; r && !fn; r = r->next)
        for (UINT32 i = 0; i < r->n; i++) {
            INT32 c;
            WindowsCompareStringOrdinal(r->ids[i], id, &c);
            if (!c) { fn = r->fns[i]; break; }
        }
    RtlReleaseSRWLockExclusive(&lock);
    return fn;
}

EXPORT HRESULT RoGetActivationFactory(HSTRING id, REFIID iid, void **out)
{
    if (!out) return E_POINTER;
    *out = NULL;
    if (!id || !iid) return E_INVALIDARG;
    if (!initialized(NULL)) return CO_E_NOTINITIALIZED;
    get_factory_fn fn = find_factory(id);
    if (!fn) return REGDB_E_CLASSNOTREG;
    IUnknown *f = NULL;
    HRESULT hr = fn(id, &f);
    if (FAILED(hr)) return hr;
    hr = f->lpVtbl->QueryInterface(f, iid, out);
    f->lpVtbl->Release(f);
    return hr;
}

typedef struct {
    HRESULT (*QueryInterface)(void *, REFIID, void **);
    ULONG   (*AddRef)(void *);
    ULONG   (*Release)(void *);
    HRESULT (*GetIids)(void *, ULONG *, IID **);
    HRESULT (*GetRuntimeClassName)(void *, HSTRING *);
    HRESULT (*GetTrustLevel)(void *, int *);
    HRESULT (*ActivateInstance)(void *, IUnknown **);
} activation_factory_vtbl;

EXPORT HRESULT RoActivateInstance(HSTRING id, IUnknown **out)
{
    if (!out) return E_POINTER;
    *out = NULL;
    void *f = NULL;
    HRESULT hr = RoGetActivationFactory(id, &IID_IActivationFactory, &f);
    if (FAILED(hr)) return hr;
    const activation_factory_vtbl *v = *(const activation_factory_vtbl **)f;
    hr = v->ActivateInstance(f, out);
    v->Release(f);
    return hr;
}

/* ---------------- errors ---------------- */

static DWORD err_slot = 0xFFFFFFFF;
static UINT32 reporting_flags;

static DWORD error_tls(void)
{
    DWORD s = __atomic_load_n(&err_slot, __ATOMIC_ACQUIRE);
    if (s != 0xFFFFFFFF) return s;
    DWORD n = TlsAlloc(), expect = 0xFFFFFFFF;
    if (!__atomic_compare_exchange_n(&err_slot, &expect, n, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) n = expect;
    return n;
}

EXPORT HRESULT SetRestrictedErrorInfo(IUnknown *info)
{
    DWORD s = error_tls();
    IUnknown *old = TlsGetValue(s);
    if (info) info->lpVtbl->AddRef(info);
    TlsSetValue(s, info);
    if (old) old->lpVtbl->Release(old);
    return S_OK;
}

EXPORT HRESULT GetRestrictedErrorInfo(IUnknown **out)
{
    if (!out) return E_POINTER;
    DWORD s = error_tls();
    *out = TlsGetValue(s);
    TlsSetValue(s, NULL);                               /* ownership moves to the caller */
    return *out ? S_OK : S_FALSE;
}

EXPORT BOOL RoOriginateError(HRESULT hr, HSTRING msg) { (void)msg; return FAILED(hr); }
EXPORT BOOL RoOriginateErrorW(HRESULT hr, UINT len, const WCHAR *msg) { (void)len; (void)msg; return FAILED(hr); }
EXPORT BOOL RoOriginateLanguageException(HRESULT hr, HSTRING msg, IUnknown *exc) { (void)msg; (void)exc; return FAILED(hr); }
EXPORT BOOL RoTransformError(HRESULT old, HRESULT now, HSTRING msg) { (void)msg; return FAILED(old) || FAILED(now); }
EXPORT BOOL RoTransformErrorW(HRESULT old, HRESULT now, UINT len, const WCHAR *msg) { (void)len; (void)msg; return FAILED(old) || FAILED(now); }
EXPORT HRESULT RoCaptureErrorContext(HRESULT hr) { (void)hr; return S_OK; }
EXPORT void RoClearError(void) { SetRestrictedErrorInfo(NULL); }
EXPORT HRESULT RoGetErrorReportingFlags(UINT32 *flags) { if (!flags) return E_POINTER; *flags = reporting_flags; return S_OK; }
EXPORT HRESULT RoSetErrorReportingFlags(UINT32 flags) { reporting_flags = flags; return S_OK; }

EXPORT HRESULT RoGetMatchingRestrictedErrorInfo(HRESULT hr, IUnknown **out)
{
    (void)hr;
    if (!out) return E_POINTER;
    HRESULT r = GetRestrictedErrorInfo(out);
    return r == S_FALSE ? S_FALSE : r;
}

EXPORT void RoFailFastWithErrorContext(HRESULT hr)
{
    (void)hr;
    __builtin_trap();
}

EXPORT HRESULT RoReportUnhandledError(IUnknown *info) { (void)info; return S_OK; }
