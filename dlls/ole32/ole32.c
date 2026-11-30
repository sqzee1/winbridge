/* ole32.c - the COM runtime corner GUI frameworks use: apartment
 * bookkeeping (no marshalling, no class registry: CoCreateInstance finds
 * nothing), the task allocator, GUIDs, and an OLE clipboard bridged to the
 * user32 clipboard (CF_UNICODETEXT). Drag and drop is accepted and never
 * starts.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "wb/minidll.h"

IMPORT DWORD  TlsAlloc(void);
IMPORT LPVOID TlsGetValue(DWORD);
IMPORT BOOL   TlsSetValue(DWORD, LPVOID);
IMPORT HANDLE GlobalAlloc(UINT, SIZE_T);
IMPORT HANDLE GlobalFree(HANDLE);
IMPORT LPVOID GlobalLock(HANDLE);
IMPORT BOOL   GlobalUnlock(HANDLE);
IMPORT SIZE_T GlobalSize(HANDLE);
IMPORT BOOL   OpenClipboard(HWND);
IMPORT BOOL   CloseClipboard(void);
IMPORT BOOL   EmptyClipboard(void);
IMPORT HANDLE GetClipboardData(UINT);
IMPORT HANDLE SetClipboardData(UINT, HANDLE);
IMPORT BOOL   IsClipboardFormatAvailable(UINT);
IMPORT BOOLEAN SystemFunction036(PVOID, ULONG);
IMPORT DWORD  GetCurrentThreadId(void);

#define CO_E_NOTINITIALIZED   ((HRESULT)0x800401F0)
#define REGDB_E_CLASSNOTREG   ((HRESULT)0x80040154)
#define RPC_E_CHANGED_MODE    ((HRESULT)0x80010106)
#define DV_E_FORMATETC        ((HRESULT)0x80040064)
#define DV_E_TYMED            ((HRESULT)0x80040069)
#define OLE_E_ADVISENOTSUPPORTED ((HRESULT)0x80040003)
#define CLIPBRD_E_CANT_OPEN   ((HRESULT)0x800401D0)
#define DATA_S_SAMEFORMATETC  ((HRESULT)0x00040130)
#define DRAGDROP_S_CANCEL     ((HRESULT)0x00040101)

#define COINIT_APARTMENTTHREADED 0x2
#define CF_UNICODETEXT 13
#define GMEM_MOVEABLE  0x0002
#define TYMED_HGLOBAL  1
#define TYMED_FILE     2
#define TYMED_ISTREAM  4
#define TYMED_ISTORAGE 8
#define DVASPECT_CONTENT 1

/* ---------------- apartments ---------------- */

/* per thread: init count in the low bits, the apartment kind in bit 31 */
static DWORD apt_slot = 0xFFFFFFFF;
DWORD ole32_main_sta;                   /* the first STA thread: APTTYPE_MAINSTA */

static DWORD apt_tls(void)
{
    DWORD s = __atomic_load_n(&apt_slot, __ATOMIC_ACQUIRE);
    if (s != 0xFFFFFFFF) return s;
    DWORD n = TlsAlloc();
    DWORD expect = 0xFFFFFFFF;
    if (!__atomic_compare_exchange_n(&apt_slot, &expect, n, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        n = expect;                     /* another thread won; its slot is the one (ours leaks) */
    return n;
}

EXPORT HRESULT CoInitializeEx(LPVOID reserved, DWORD model)
{
    (void)reserved;
    DWORD slot = apt_tls();
    ULONG_PTR v = (ULONG_PTR)TlsGetValue(slot);
    ULONG_PTR sta = (model & COINIT_APARTMENTTHREADED) ? 0x80000000u : 0;
    if (v) {
        if ((v & 0x80000000u) != sta) return RPC_E_CHANGED_MODE;
        TlsSetValue(slot, (LPVOID)(v + 1));
        return S_FALSE;
    }
    TlsSetValue(slot, (LPVOID)(sta | 1));
    if (sta) {
        DWORD none = 0;
        __atomic_compare_exchange_n(&ole32_main_sta, &none, GetCurrentThreadId(), 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    }
    return S_OK;
}

/* for com.c: the calling thread's apartment word (0: not initialized) */
ULONG_PTR ole32_apartment(void) { return (ULONG_PTR)TlsGetValue(apt_tls()); }

EXPORT HRESULT CoInitialize(LPVOID reserved) { return CoInitializeEx(reserved, COINIT_APARTMENTTHREADED); }

EXPORT void CoUninitialize(void)
{
    DWORD slot = apt_tls();
    ULONG_PTR v = (ULONG_PTR)TlsGetValue(slot);
    if (!(v & 0x7FFFFFFF)) return;
    v--;
    TlsSetValue(slot, (LPVOID)((v & 0x7FFFFFFF) ? v : 0));
    if (!(v & 0x7FFFFFFF)) {
        DWORD me = GetCurrentThreadId();
        __atomic_compare_exchange_n(&ole32_main_sta, &me, 0, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    }
}

EXPORT HRESULT OleInitialize(LPVOID reserved)
{
    (void)reserved;
    return CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
}

EXPORT void OleUninitialize(void) { CoUninitialize(); }

EXPORT HRESULT CoCreateInstance(REFCLSID clsid, IUnknown *outer, DWORD ctx, REFIID iid, void **out)
{
    (void)clsid; (void)outer; (void)ctx; (void)iid;
    if (!out) return E_POINTER;
    *out = NULL;
    return REGDB_E_CLASSNOTREG;
}

EXPORT HRESULT CoLockObjectExternal(IUnknown *obj, BOOL lock, BOOL last) { (void)obj; (void)lock; (void)last; return S_OK; }

/* ---------------- task allocator ---------------- */

EXPORT LPVOID CoTaskMemAlloc(SIZE_T n) { return heap_alloc(n ? n : 1); }
EXPORT void   CoTaskMemFree(LPVOID p) { heap_free(p); }

EXPORT LPVOID CoTaskMemRealloc(LPVOID p, SIZE_T n)
{
    if (!p) return CoTaskMemAlloc(n);
    if (!n) { heap_free(p); return NULL; }
    return RtlReAllocateHeap(GetProcessHeap(), 0, p, n);
}

typedef struct IMalloc IMalloc;
typedef struct {
    HRESULT (*QueryInterface)(IMalloc *, REFIID, void **);
    ULONG   (*AddRef)(IMalloc *);
    ULONG   (*Release)(IMalloc *);
    LPVOID  (*Alloc)(IMalloc *, SIZE_T);
    LPVOID  (*Realloc)(IMalloc *, LPVOID, SIZE_T);
    void    (*Free)(IMalloc *, LPVOID);
    SIZE_T  (*GetSize)(IMalloc *, LPVOID);
    int     (*DidAlloc)(IMalloc *, LPVOID);
    void    (*HeapMinimize)(IMalloc *);
} IMallocVtbl;
struct IMalloc { const IMallocVtbl *lpVtbl; };

static const IID IID_IUnknown = OLE_IID(0x00000000);
static const IID IID_IMalloc = OLE_IID(0x00000002);

static HRESULT malloc_qi(IMalloc *m, REFIID iid, void **out)
{
    if (guid_eq(iid, &IID_IUnknown) || guid_eq(iid, &IID_IMalloc)) { *out = m; return S_OK; }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG  malloc_addref(IMalloc *m) { (void)m; return 1; }
static LPVOID malloc_alloc(IMalloc *m, SIZE_T n) { (void)m; return CoTaskMemAlloc(n); }
static LPVOID malloc_realloc(IMalloc *m, LPVOID p, SIZE_T n) { (void)m; return CoTaskMemRealloc(p, n); }
static void   malloc_free(IMalloc *m, LPVOID p) { (void)m; CoTaskMemFree(p); }
static SIZE_T malloc_size(IMalloc *m, LPVOID p) { (void)m; (void)p; return (SIZE_T)-1; }
static int    malloc_did(IMalloc *m, LPVOID p) { (void)m; (void)p; return -1; }
static void   malloc_min(IMalloc *m) { (void)m; }

static const IMallocVtbl malloc_vtbl = {
    malloc_qi, malloc_addref, malloc_addref, malloc_alloc, malloc_realloc, malloc_free,
    malloc_size, malloc_did, malloc_min,
};
static IMalloc task_malloc = { &malloc_vtbl };

EXPORT HRESULT CoGetMalloc(DWORD ctx, IMalloc **out)
{
    (void)ctx;
    if (!out) return E_POINTER;
    *out = &task_malloc;
    return S_OK;
}

/* ---------------- GUIDs ---------------- */

EXPORT HRESULT CoCreateGuid(GUID *g)
{
    if (!g) return E_INVALIDARG;
    if (!SystemFunction036(g, sizeof *g)) return E_FAIL;
    g->Data3 = (WORD)((g->Data3 & 0x0FFF) | 0x4000);         /* version 4 */
    g->Data4[0] = (BYTE)((g->Data4[0] & 0x3F) | 0x80);       /* RFC 4122 variant */
    return S_OK;
}

static WCHAR *put_hex(WCHAR *p, uint64_t v, int digits)
{
    static const char hex[] = "0123456789ABCDEF";
    for (int i = digits - 1; i >= 0; i--) *p++ = (WCHAR)hex[(v >> (i * 4)) & 0xF];
    return p;
}

EXPORT int StringFromGUID2(REFGUID g, LPWSTR buf, int cap)
{
    if (!g || !buf || cap < 39) return 0;
    WCHAR *p = buf;
    *p++ = '{';
    p = put_hex(p, g->Data1, 8);
    *p++ = '-';
    p = put_hex(p, g->Data2, 4);
    *p++ = '-';
    p = put_hex(p, g->Data3, 4);
    *p++ = '-';
    for (int i = 0; i < 8; i++) {
        if (i == 2) *p++ = '-';
        p = put_hex(p, g->Data4[i], 2);
    }
    *p++ = '}';
    *p = 0;
    return 39;
}

/* ---------------- data objects ---------------- */

typedef struct {
    WORD cfFormat;
    void *ptd;
    DWORD dwAspect;
    LONG lindex;
    DWORD tymed;
} FORMATETC;

typedef struct {
    DWORD tymed;
    union { HANDLE hGlobal; LPWSTR lpszFileName; IUnknown *pstm; };
    IUnknown *pUnkForRelease;
} STGMEDIUM;

EXPORT void ReleaseStgMedium(STGMEDIUM *m)
{
    if (!m) return;
    IUnknown *owner = m->pUnkForRelease;
    switch (m->tymed) {
    case TYMED_HGLOBAL:
        if (!owner && m->hGlobal) GlobalFree(m->hGlobal);
        break;
    case TYMED_FILE:
        if (!owner) CoTaskMemFree(m->lpszFileName);
        break;
    case TYMED_ISTREAM:
    case TYMED_ISTORAGE:
        if (m->pstm) m->pstm->lpVtbl->Release(m->pstm);
        break;
    }
    if (owner) owner->lpVtbl->Release(owner);
    m->tymed = 0;
    m->hGlobal = NULL;
    m->pUnkForRelease = NULL;
}

typedef struct IDataObject IDataObject;
typedef struct IEnumFORMATETC IEnumFORMATETC;

typedef struct {
    HRESULT (*QueryInterface)(IDataObject *, REFIID, void **);
    ULONG   (*AddRef)(IDataObject *);
    ULONG   (*Release)(IDataObject *);
    HRESULT (*GetData)(IDataObject *, FORMATETC *, STGMEDIUM *);
    HRESULT (*GetDataHere)(IDataObject *, FORMATETC *, STGMEDIUM *);
    HRESULT (*QueryGetData)(IDataObject *, FORMATETC *);
    HRESULT (*GetCanonicalFormatEtc)(IDataObject *, FORMATETC *, FORMATETC *);
    HRESULT (*SetData)(IDataObject *, FORMATETC *, STGMEDIUM *, BOOL);
    HRESULT (*EnumFormatEtc)(IDataObject *, DWORD, IEnumFORMATETC **);
    HRESULT (*DAdvise)(IDataObject *, FORMATETC *, DWORD, void *, DWORD *);
    HRESULT (*DUnadvise)(IDataObject *, DWORD);
    HRESULT (*EnumDAdvise)(IDataObject *, void **);
} IDataObjectVtbl;
struct IDataObject { const IDataObjectVtbl *lpVtbl; };

typedef struct {
    HRESULT (*QueryInterface)(IEnumFORMATETC *, REFIID, void **);
    ULONG   (*AddRef)(IEnumFORMATETC *);
    ULONG   (*Release)(IEnumFORMATETC *);
    HRESULT (*Next)(IEnumFORMATETC *, ULONG, FORMATETC *, ULONG *);
    HRESULT (*Skip)(IEnumFORMATETC *, ULONG);
    HRESULT (*Reset)(IEnumFORMATETC *);
    HRESULT (*Clone)(IEnumFORMATETC *, IEnumFORMATETC **);
} IEnumFORMATETCVtbl;
struct IEnumFORMATETC { const IEnumFORMATETCVtbl *lpVtbl; };

static const IID IID_IDataObject = OLE_IID(0x0000010E);
static const IID IID_IEnumFORMATETC = OLE_IID(0x00000103);

/* -- enumerator over the formats the user32 clipboard has (text only) -- */

struct fmt_enum { IEnumFORMATETC iface; LONG refs; ULONG pos, count; };

static const IEnumFORMATETCVtbl fmt_enum_vtbl;

static IEnumFORMATETC *fmt_enum_new(ULONG pos)
{
    struct fmt_enum *e = heap_alloc(sizeof *e);
    if (!e) return NULL;
    e->iface.lpVtbl = &fmt_enum_vtbl;
    e->refs = 1;
    e->pos = pos;
    e->count = IsClipboardFormatAvailable(CF_UNICODETEXT) ? 1 : 0;
    return &e->iface;
}

static HRESULT fe_qi(IEnumFORMATETC *self, REFIID iid, void **out)
{
    if (guid_eq(iid, &IID_IUnknown) || guid_eq(iid, &IID_IEnumFORMATETC)) {
        self->lpVtbl->AddRef(self);
        *out = self;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG fe_addref(IEnumFORMATETC *self) { return (ULONG)__atomic_add_fetch(&((struct fmt_enum *)self)->refs, 1, __ATOMIC_ACQ_REL); }
static ULONG fe_release(IEnumFORMATETC *self)
{
    LONG n = __atomic_sub_fetch(&((struct fmt_enum *)self)->refs, 1, __ATOMIC_ACQ_REL);
    if (!n) heap_free(self);
    return (ULONG)n;
}
static HRESULT fe_next(IEnumFORMATETC *self, ULONG n, FORMATETC *out, ULONG *fetched)
{
    struct fmt_enum *e = (struct fmt_enum *)self;
    ULONG got = 0;
    while (got < n && e->pos < e->count) {
        FORMATETC f = { CF_UNICODETEXT, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
        out[got++] = f;
        e->pos++;
    }
    if (fetched) *fetched = got;
    return got == n ? S_OK : S_FALSE;
}
static HRESULT fe_skip(IEnumFORMATETC *self, ULONG n)
{
    struct fmt_enum *e = (struct fmt_enum *)self;
    e->pos += n;
    if (e->pos > e->count) { e->pos = e->count; return S_FALSE; }
    return S_OK;
}
static HRESULT fe_reset(IEnumFORMATETC *self) { ((struct fmt_enum *)self)->pos = 0; return S_OK; }
static HRESULT fe_clone(IEnumFORMATETC *self, IEnumFORMATETC **out)
{
    *out = fmt_enum_new(((struct fmt_enum *)self)->pos);
    return *out ? S_OK : E_OUTOFMEMORY;
}

static const IEnumFORMATETCVtbl fmt_enum_vtbl = { fe_qi, fe_addref, fe_release, fe_next, fe_skip, fe_reset, fe_clone };

/* -- the data object OleGetClipboard returns when nobody in this process owns it -- */

static HRESULT cb_qi(IDataObject *self, REFIID iid, void **out)
{
    if (guid_eq(iid, &IID_IUnknown) || guid_eq(iid, &IID_IDataObject)) { *out = self; return S_OK; }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG cb_addref(IDataObject *self) { (void)self; return 2; }
static ULONG cb_release(IDataObject *self) { (void)self; return 1; }

static HRESULT cb_query(IDataObject *self, FORMATETC *f)
{
    (void)self;
    if (!f) return E_INVALIDARG;
    if (f->cfFormat != CF_UNICODETEXT) return DV_E_FORMATETC;
    if (!(f->tymed & TYMED_HGLOBAL)) return DV_E_TYMED;
    return IsClipboardFormatAvailable(CF_UNICODETEXT) ? S_OK : DV_E_FORMATETC;
}

static HRESULT cb_get(IDataObject *self, FORMATETC *f, STGMEDIUM *m)
{
    HRESULT hr = cb_query(self, f);
    if (hr) return hr;
    if (!m) return E_INVALIDARG;
    if (!OpenClipboard(NULL)) return CLIPBRD_E_CANT_OPEN;
    HANDLE src = GetClipboardData(CF_UNICODETEXT);
    HANDLE copy = NULL;
    if (src) {
        SIZE_T n = GlobalSize(src);
        void *s = GlobalLock(src);
        if (s && (copy = GlobalAlloc(GMEM_MOVEABLE, n))) {
            void *d = GlobalLock(copy);
            memcpy(d, s, n);
            GlobalUnlock(copy);
        }
        if (s) GlobalUnlock(src);
    }
    CloseClipboard();
    if (!copy) return DV_E_FORMATETC;
    m->tymed = TYMED_HGLOBAL;
    m->hGlobal = copy;
    m->pUnkForRelease = NULL;
    return S_OK;
}

static HRESULT cb_get_here(IDataObject *self, FORMATETC *f, STGMEDIUM *m) { (void)self; (void)f; (void)m; return E_NOTIMPL; }
static HRESULT cb_canon(IDataObject *self, FORMATETC *in, FORMATETC *out)
{
    (void)self; (void)in;
    if (out) out->ptd = NULL;
    return DATA_S_SAMEFORMATETC;
}
static HRESULT cb_set(IDataObject *self, FORMATETC *f, STGMEDIUM *m, BOOL rel) { (void)self; (void)f; (void)m; (void)rel; return E_NOTIMPL; }
static HRESULT cb_enum(IDataObject *self, DWORD dir, IEnumFORMATETC **out)
{
    (void)self;
    if (!out) return E_INVALIDARG;
    if (dir != 1 /* DATADIR_GET */) { *out = NULL; return E_NOTIMPL; }
    *out = fmt_enum_new(0);
    return *out ? S_OK : E_OUTOFMEMORY;
}
static HRESULT cb_dadvise(IDataObject *self, FORMATETC *f, DWORD a, void *s, DWORD *c) { (void)self; (void)f; (void)a; (void)s; (void)c; return OLE_E_ADVISENOTSUPPORTED; }
static HRESULT cb_dunadvise(IDataObject *self, DWORD c) { (void)self; (void)c; return OLE_E_ADVISENOTSUPPORTED; }
static HRESULT cb_enumdadvise(IDataObject *self, void **out) { (void)self; if (out) *out = NULL; return OLE_E_ADVISENOTSUPPORTED; }

static const IDataObjectVtbl cb_vtbl = {
    cb_qi, cb_addref, cb_release, cb_get, cb_get_here, cb_query, cb_canon, cb_set, cb_enum,
    cb_dadvise, cb_dunadvise, cb_enumdadvise,
};
static IDataObject clip_object = { &cb_vtbl };

/* ---------------- OLE clipboard ---------------- */

static IDataObject *clip_owner;         /* the object this process put there, AddRef'd */

EXPORT HRESULT OleSetClipboard(IDataObject *obj)
{
    IDataObject *old = __atomic_exchange_n(&clip_owner, NULL, __ATOMIC_ACQ_REL);
    if (old) old->lpVtbl->Release(old);
    if (!OpenClipboard(NULL)) return CLIPBRD_E_CANT_OPEN;
    EmptyClipboard();
    if (obj) {
        FORMATETC f = { CF_UNICODETEXT, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
        STGMEDIUM m = { 0 };
        if (obj->lpVtbl->GetData(obj, &f, &m) == S_OK) {
            if (m.tymed == TYMED_HGLOBAL && m.hGlobal) {
                SIZE_T n = GlobalSize(m.hGlobal);
                void *s = GlobalLock(m.hGlobal);
                HANDLE copy = s ? GlobalAlloc(GMEM_MOVEABLE, n) : NULL;
                if (copy) {
                    memcpy(GlobalLock(copy), s, n);
                    GlobalUnlock(copy);
                    if (!SetClipboardData(CF_UNICODETEXT, copy)) GlobalFree(copy);
                }
                if (s) GlobalUnlock(m.hGlobal);
            }
            ReleaseStgMedium(&m);
        }
        obj->lpVtbl->AddRef(obj);
        clip_owner = obj;
    }
    CloseClipboard();
    return S_OK;
}

EXPORT HRESULT OleGetClipboard(IDataObject **out)
{
    if (!out) return E_INVALIDARG;
    IDataObject *own = clip_owner;
    if (own) {
        own->lpVtbl->AddRef(own);
        *out = own;
    } else {
        *out = &clip_object;
    }
    return S_OK;
}

EXPORT HRESULT OleIsCurrentClipboard(IDataObject *obj)
{
    return obj && obj == clip_owner ? S_OK : S_FALSE;
}

/* the text already sits in the user32 clipboard: just let the object go */
EXPORT HRESULT OleFlushClipboard(void)
{
    IDataObject *old = __atomic_exchange_n(&clip_owner, NULL, __ATOMIC_ACQ_REL);
    if (old) old->lpVtbl->Release(old);
    return S_OK;
}

/* ---------------- drag and drop: accepted, never starts ---------------- */

EXPORT HRESULT RegisterDragDrop(HWND hwnd, IUnknown *target) { (void)hwnd; (void)target; return S_OK; }
EXPORT HRESULT RevokeDragDrop(HWND hwnd) { (void)hwnd; return S_OK; }

EXPORT HRESULT DoDragDrop(IDataObject *obj, IUnknown *source, DWORD allowed, DWORD *effect)
{
    (void)obj; (void)source; (void)allowed;
    if (effect) *effect = 0;
    return DRAGDROP_S_CANCEL;
}
