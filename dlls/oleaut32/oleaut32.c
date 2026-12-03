/* oleaut32.c - OLE automation: BSTRs, VARIANT basics and SAFEARRAYs.
 * A BSTR is a WCHAR string preceded by its byte length (a DWORD) and
 * always followed by a NUL WCHAR; the pointer handed out is the string.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "wb/minidll.h"

typedef WCHAR *BSTR;
typedef unsigned short VARTYPE;

#define DISP_E_BADINDEX     ((HRESULT)0x8002000B)
#define DISP_E_ARRAYISLOCKED ((HRESULT)0x8002000D)
#define DISP_E_BADVARTYPE   ((HRESULT)0x80020008)
#define E_UNEXPECTED        ((HRESULT)0x8000FFFF)

/* ---------------- BSTR ---------------- */

static BSTR bstr_alloc(DWORD bytes)
{
    DWORD *p = heap_alloc(sizeof(DWORD) + bytes + 2 * sizeof(WCHAR));
    if (!p) return NULL;
    *p = bytes;
    BYTE *s = (BYTE *)(p + 1);
    s[bytes] = s[bytes + 1] = 0;
    return (BSTR)s;
}

static DWORD *bstr_head(BSTR s) { return (DWORD *)s - 1; }

EXPORT void SysFreeString(BSTR s) { if (s) heap_free(bstr_head(s)); }
EXPORT UINT SysStringByteLen(BSTR s) { return s ? *bstr_head(s) : 0; }
EXPORT UINT SysStringLen(BSTR s) { return s ? *bstr_head(s) / sizeof(WCHAR) : 0; }

EXPORT BSTR SysAllocStringByteLen(const char *src, UINT bytes)
{
    BSTR s = bstr_alloc(bytes);
    if (s && src) memcpy(s, src, bytes);
    else if (s) memset(s, 0, bytes);
    return s;
}

EXPORT BSTR SysAllocStringLen(const WCHAR *src, UINT len)
{
    BSTR s = bstr_alloc(len * sizeof(WCHAR));
    if (!s) return NULL;
    if (src) memcpy(s, src, len * sizeof(WCHAR));
    else memset(s, 0, len * sizeof(WCHAR));
    return s;
}

EXPORT BSTR SysAllocString(const WCHAR *src)
{
    return src ? SysAllocStringLen(src, (UINT)wcslen(src)) : NULL;
}

EXPORT int SysReAllocStringLen(BSTR *old, const WCHAR *src, UINT len)
{
    if (!old) return FALSE;
    BSTR s = SysAllocStringLen(src, len);       /* src may point into *old */
    if (!s) return FALSE;
    SysFreeString(*old);
    *old = s;
    return TRUE;
}

EXPORT int SysReAllocString(BSTR *old, const WCHAR *src)
{
    if (!old) return FALSE;
    BSTR s = SysAllocString(src);
    if (src && !s) return FALSE;
    SysFreeString(*old);
    *old = s;
    return TRUE;
}

/* ---------------- VARIANT ---------------- */

enum { VT_EMPTY = 0, VT_NULL = 1, VT_I2 = 2, VT_I4 = 3, VT_R4 = 4, VT_R8 = 5, VT_CY = 6, VT_DATE = 7,
       VT_BSTR = 8, VT_DISPATCH = 9, VT_ERROR = 10, VT_BOOL = 11, VT_VARIANT = 12, VT_UNKNOWN = 13,
       VT_DECIMAL = 14, VT_I1 = 16, VT_UI1 = 17, VT_UI2 = 18, VT_UI4 = 19, VT_I8 = 20, VT_UI8 = 21,
       VT_INT = 22, VT_UINT = 23, VT_RECORD = 36, VT_ARRAY = 0x2000, VT_BYREF = 0x4000 };

typedef struct SAFEARRAY SAFEARRAY;

typedef struct {
    VARTYPE vt;
    WORD r1, r2, r3;
    union {
        LONGLONG llVal;
        BSTR bstrVal;
        IUnknown *punkVal;
        SAFEARRAY *parray;
        void *byref;
        BYTE pad[16];
    };
} VARIANT;                                      /* 24 bytes, like Windows x64 */

EXPORT HRESULT SafeArrayDestroy(SAFEARRAY *psa);
EXPORT HRESULT SafeArrayCopy(SAFEARRAY *psa, SAFEARRAY **out);

EXPORT void VariantInit(VARIANT *v) { if (v) v->vt = VT_EMPTY; }

EXPORT HRESULT VariantClear(VARIANT *v)
{
    if (!v) return E_INVALIDARG;
    if (!(v->vt & VT_BYREF)) {
        if (v->vt & VT_ARRAY) SafeArrayDestroy(v->parray);
        else if (v->vt == VT_BSTR) SysFreeString(v->bstrVal);
        else if ((v->vt == VT_UNKNOWN || v->vt == VT_DISPATCH) && v->punkVal)
            v->punkVal->lpVtbl->Release(v->punkVal);
    }
    v->vt = VT_EMPTY;
    return S_OK;
}

EXPORT HRESULT VariantCopy(VARIANT *dst, const VARIANT *src)
{
    if (!dst || !src) return E_INVALIDARG;
    if (dst == src) return S_OK;
    VARIANT tmp = *src;
    if (!(src->vt & VT_BYREF)) {
        if (src->vt & VT_ARRAY) {
            HRESULT hr = SafeArrayCopy(src->parray, &tmp.parray);
            if (hr) return hr;
        } else if (src->vt == VT_BSTR && src->bstrVal) {
            tmp.bstrVal = SysAllocStringByteLen((const char *)src->bstrVal, SysStringByteLen(src->bstrVal));
            if (!tmp.bstrVal) return E_OUTOFMEMORY;
        } else if ((src->vt == VT_UNKNOWN || src->vt == VT_DISPATCH) && src->punkVal) {
            src->punkVal->lpVtbl->AddRef(src->punkVal);
        }
    }
    VariantClear(dst);
    *dst = tmp;
    return S_OK;
}

/* ---------------- SAFEARRAY ---------------- */

typedef struct { ULONG cElements; LONG lLbound; } SAFEARRAYBOUND;

struct SAFEARRAY {
    USHORT cDims;
    USHORT fFeatures;
    ULONG cbElements;
    ULONG cLocks;
    void *pvData;
    SAFEARRAYBOUND rgsabound[1];        /* stored in reverse order: last dimension first */
};

#define FADF_STATIC      0x0002
#define FADF_EMBEDDED    0x0004
#define FADF_FIXEDSIZE   0x0010
#define FADF_BSTR        0x0100
#define FADF_UNKNOWN     0x0200
#define FADF_DISPATCH    0x0400
#define FADF_VARIANT     0x0800
#define FADF_HAVEVARTYPE 0x0080

/* a descriptor is preceded by 16 bytes; the VARTYPE sits at -4 */
static VARTYPE *sa_vt(SAFEARRAY *psa) { return (VARTYPE *)((BYTE *)psa - 4); }

static ULONG vt_size(VARTYPE vt)
{
    switch (vt) {
    case VT_I1: case VT_UI1: return 1;
    case VT_I2: case VT_UI2: case VT_BOOL: return 2;
    case VT_I4: case VT_UI4: case VT_R4: case VT_INT: case VT_UINT: case VT_ERROR: return 4;
    case VT_I8: case VT_UI8: case VT_R8: case VT_CY: case VT_DATE: return 8;
    case VT_BSTR: case VT_UNKNOWN: case VT_DISPATCH: return sizeof(void *);
    case VT_DECIMAL: return 16;
    case VT_VARIANT: return sizeof(VARIANT);
    }
    return 0;
}

static ULONG sa_count(const SAFEARRAY *psa)
{
    ULONG n = 1;
    for (USHORT i = 0; i < psa->cDims; i++) n *= psa->rgsabound[i].cElements;
    return n;
}

EXPORT HRESULT SafeArrayAllocDescriptor(UINT dims, SAFEARRAY **out)
{
    if (!out || !dims || dims > 0xFFFF) return E_INVALIDARG;
    SIZE_T size = 16 + sizeof(SAFEARRAY) + (dims - 1) * sizeof(SAFEARRAYBOUND);
    BYTE *p = heap_zalloc(size);
    if (!p) return E_OUTOFMEMORY;
    SAFEARRAY *psa = (SAFEARRAY *)(p + 16);
    psa->cDims = (USHORT)dims;
    *out = psa;
    return S_OK;
}

EXPORT HRESULT SafeArrayAllocData(SAFEARRAY *psa)
{
    if (!psa) return E_INVALIDARG;
    psa->pvData = heap_zalloc((SIZE_T)sa_count(psa) * psa->cbElements + 1);
    return psa->pvData ? S_OK : E_OUTOFMEMORY;
}

EXPORT HRESULT SafeArrayDestroyDescriptor(SAFEARRAY *psa)
{
    if (!psa) return S_OK;
    if (psa->cLocks) return DISP_E_ARRAYISLOCKED;
    heap_free((BYTE *)psa - 16);
    return S_OK;
}

EXPORT HRESULT SafeArrayDestroyData(SAFEARRAY *psa)
{
    if (!psa) return E_INVALIDARG;
    if (psa->cLocks) return DISP_E_ARRAYISLOCKED;
    if (!psa->pvData) return S_OK;
    ULONG n = sa_count(psa);
    if (psa->fFeatures & FADF_BSTR)
        for (ULONG i = 0; i < n; i++) SysFreeString(((BSTR *)psa->pvData)[i]);
    else if (psa->fFeatures & (FADF_UNKNOWN | FADF_DISPATCH))
        for (ULONG i = 0; i < n; i++) {
            IUnknown *u = ((IUnknown **)psa->pvData)[i];
            if (u) u->lpVtbl->Release(u);
        }
    else if (psa->fFeatures & FADF_VARIANT)
        for (ULONG i = 0; i < n; i++) VariantClear(&((VARIANT *)psa->pvData)[i]);
    if (!(psa->fFeatures & (FADF_STATIC | FADF_EMBEDDED))) {
        heap_free(psa->pvData);
        psa->pvData = NULL;
    } else {
        memset(psa->pvData, 0, (SIZE_T)n * psa->cbElements);
    }
    return S_OK;
}

EXPORT HRESULT SafeArrayDestroy(SAFEARRAY *psa)
{
    if (!psa) return S_OK;
    if (psa->cLocks) return DISP_E_ARRAYISLOCKED;
    HRESULT hr = SafeArrayDestroyData(psa);
    if (hr) return hr;
    return SafeArrayDestroyDescriptor(psa);
}

static USHORT vt_features(VARTYPE vt)
{
    switch (vt) {
    case VT_BSTR: return FADF_BSTR | FADF_HAVEVARTYPE;
    case VT_UNKNOWN: return FADF_UNKNOWN | FADF_HAVEVARTYPE;
    case VT_DISPATCH: return FADF_DISPATCH | FADF_HAVEVARTYPE;
    case VT_VARIANT: return FADF_VARIANT | FADF_HAVEVARTYPE;
    }
    return FADF_HAVEVARTYPE;
}

EXPORT SAFEARRAY *SafeArrayCreate(VARTYPE vt, UINT dims, SAFEARRAYBOUND *bounds)
{
    ULONG size = vt_size(vt);
    if (!size || !bounds) return NULL;
    SAFEARRAY *psa;
    if (SafeArrayAllocDescriptor(dims, &psa)) return NULL;
    psa->cbElements = size;
    psa->fFeatures = vt_features(vt);
    *sa_vt(psa) = vt;
    for (UINT i = 0; i < dims; i++) psa->rgsabound[dims - 1 - i] = bounds[i];
    if (SafeArrayAllocData(psa)) { SafeArrayDestroyDescriptor(psa); return NULL; }
    return psa;
}

EXPORT SAFEARRAY *SafeArrayCreateVector(VARTYPE vt, LONG lbound, ULONG count)
{
    SAFEARRAYBOUND b = { count, lbound };
    return SafeArrayCreate(vt, 1, &b);
}

EXPORT HRESULT SafeArrayGetVartype(SAFEARRAY *psa, VARTYPE *vt)
{
    if (!psa || !vt) return E_INVALIDARG;
    if (psa->fFeatures & FADF_HAVEVARTYPE) *vt = *sa_vt(psa);
    else if (psa->fFeatures & FADF_BSTR) *vt = VT_BSTR;
    else if (psa->fFeatures & FADF_UNKNOWN) *vt = VT_UNKNOWN;
    else if (psa->fFeatures & FADF_DISPATCH) *vt = VT_DISPATCH;
    else if (psa->fFeatures & FADF_VARIANT) *vt = VT_VARIANT;
    else return DISP_E_BADVARTYPE;
    return S_OK;
}

EXPORT UINT SafeArrayGetDim(SAFEARRAY *psa) { return psa ? psa->cDims : 0; }
EXPORT UINT SafeArrayGetElemsize(SAFEARRAY *psa) { return psa ? psa->cbElements : 0; }

/* dim is 1-based and counts from the first dimension the caller declared */
EXPORT HRESULT SafeArrayGetLBound(SAFEARRAY *psa, UINT dim, LONG *out)
{
    if (!psa || !out) return E_INVALIDARG;
    if (!dim || dim > psa->cDims) return DISP_E_BADINDEX;
    *out = psa->rgsabound[psa->cDims - dim].lLbound;
    return S_OK;
}

EXPORT HRESULT SafeArrayGetUBound(SAFEARRAY *psa, UINT dim, LONG *out)
{
    if (!psa || !out) return E_INVALIDARG;
    if (!dim || dim > psa->cDims) return DISP_E_BADINDEX;
    const SAFEARRAYBOUND *b = &psa->rgsabound[psa->cDims - dim];
    *out = b->lLbound + (LONG)b->cElements - 1;
    return S_OK;
}

EXPORT HRESULT SafeArrayLock(SAFEARRAY *psa)
{
    if (!psa) return E_INVALIDARG;
    if (__atomic_add_fetch(&psa->cLocks, 1, __ATOMIC_ACQ_REL) > 0xFFFF) {
        __atomic_sub_fetch(&psa->cLocks, 1, __ATOMIC_ACQ_REL);
        return E_UNEXPECTED;
    }
    return S_OK;
}

EXPORT HRESULT SafeArrayUnlock(SAFEARRAY *psa)
{
    if (!psa) return E_INVALIDARG;
    ULONG n = __atomic_load_n(&psa->cLocks, __ATOMIC_ACQUIRE);
    if (!n) return E_UNEXPECTED;
    __atomic_sub_fetch(&psa->cLocks, 1, __ATOMIC_ACQ_REL);
    return S_OK;
}

EXPORT HRESULT SafeArrayAccessData(SAFEARRAY *psa, void **data)
{
    if (!psa || !data) return E_INVALIDARG;
    HRESULT hr = SafeArrayLock(psa);
    *data = hr ? NULL : psa->pvData;
    return hr;
}

EXPORT HRESULT SafeArrayUnaccessData(SAFEARRAY *psa) { return SafeArrayUnlock(psa); }

/* indices come in declaration order, like the bounds given to SafeArrayCreate */
static void *sa_element(SAFEARRAY *psa, const LONG *idx)
{
    ULONG offset = 0, mult = 1;
    for (USHORT d = 0; d < psa->cDims; d++) {
        const SAFEARRAYBOUND *b = &psa->rgsabound[psa->cDims - 1 - d];
        LONG i = idx[d] - b->lLbound;
        if (i < 0 || (ULONG)i >= b->cElements) return NULL;
        offset += (ULONG)i * mult;
        mult *= b->cElements;
    }
    return (BYTE *)psa->pvData + (SIZE_T)offset * psa->cbElements;
}

EXPORT HRESULT SafeArrayGetElement(SAFEARRAY *psa, LONG *idx, void *out)
{
    if (!psa || !idx || !out) return E_INVALIDARG;
    void *el = sa_element(psa, idx);
    if (!el) return DISP_E_BADINDEX;
    if (psa->fFeatures & FADF_BSTR) {
        BSTR s = *(BSTR *)el;
        BSTR copy = s ? SysAllocStringByteLen((const char *)s, SysStringByteLen(s)) : NULL;
        if (s && !copy) return E_OUTOFMEMORY;
        *(BSTR *)out = copy;
    } else if (psa->fFeatures & (FADF_UNKNOWN | FADF_DISPATCH)) {
        IUnknown *u = *(IUnknown **)el;
        if (u) u->lpVtbl->AddRef(u);
        *(IUnknown **)out = u;
    } else if (psa->fFeatures & FADF_VARIANT) {
        VariantInit(out);
        return VariantCopy(out, el);
    } else {
        memcpy(out, el, psa->cbElements);
    }
    return S_OK;
}

EXPORT HRESULT SafeArrayPutElement(SAFEARRAY *psa, LONG *idx, void *value)
{
    if (!psa || !idx) return E_INVALIDARG;
    void *el = sa_element(psa, idx);
    if (!el) return DISP_E_BADINDEX;
    if (psa->fFeatures & FADF_BSTR) {
        BSTR s = value;
        BSTR copy = s ? SysAllocStringByteLen((const char *)s, SysStringByteLen(s)) : NULL;
        if (s && !copy) return E_OUTOFMEMORY;
        SysFreeString(*(BSTR *)el);
        *(BSTR *)el = copy;
    } else if (psa->fFeatures & (FADF_UNKNOWN | FADF_DISPATCH)) {
        IUnknown *u = value, *old = *(IUnknown **)el;
        if (u) u->lpVtbl->AddRef(u);
        if (old) old->lpVtbl->Release(old);
        *(IUnknown **)el = u;
    } else if (psa->fFeatures & FADF_VARIANT) {
        return VariantCopy(el, value);
    } else {
        if (!value) return E_INVALIDARG;
        memcpy(el, value, psa->cbElements);
    }
    return S_OK;
}

EXPORT HRESULT SafeArrayCopy(SAFEARRAY *psa, SAFEARRAY **out)
{
    if (!out) return E_INVALIDARG;
    *out = NULL;
    if (!psa) return S_OK;
    SAFEARRAY *n;
    HRESULT hr = SafeArrayAllocDescriptor(psa->cDims, &n);
    if (hr) return hr;
    *sa_vt(n) = *sa_vt(psa);
    n->fFeatures = psa->fFeatures & ~(FADF_STATIC | FADF_EMBEDDED | FADF_FIXEDSIZE);
    n->cbElements = psa->cbElements;
    memcpy(n->rgsabound, psa->rgsabound, psa->cDims * sizeof(SAFEARRAYBOUND));
    if ((hr = SafeArrayAllocData(n))) { SafeArrayDestroyDescriptor(n); return hr; }
    ULONG count = sa_count(psa);
    if (psa->pvData) {
        if (psa->fFeatures & FADF_BSTR) {
            for (ULONG i = 0; i < count; i++) {
                BSTR s = ((BSTR *)psa->pvData)[i];
                if (s && !(((BSTR *)n->pvData)[i] = SysAllocStringByteLen((const char *)s, SysStringByteLen(s)))) {
                    SafeArrayDestroy(n);
                    return E_OUTOFMEMORY;
                }
            }
        } else if (psa->fFeatures & (FADF_UNKNOWN | FADF_DISPATCH)) {
            for (ULONG i = 0; i < count; i++) {
                IUnknown *u = ((IUnknown **)psa->pvData)[i];
                if (u) u->lpVtbl->AddRef(u);
                ((IUnknown **)n->pvData)[i] = u;
            }
        } else if (psa->fFeatures & FADF_VARIANT) {
            for (ULONG i = 0; i < count; i++)
                if ((hr = VariantCopy(&((VARIANT *)n->pvData)[i], &((VARIANT *)psa->pvData)[i]))) {
                    SafeArrayDestroy(n);
                    return hr;
                }
        } else {
            memcpy(n->pvData, psa->pvData, (SIZE_T)count * psa->cbElements);
        }
    }
    *out = n;
    return S_OK;
}

/* property sheets for ActiveX controls: no UI here (phase 8e) */
EXPORT HRESULT OleCreatePropertyFrameIndirect(void *params)
{
    (void)params;
    return E_NOTIMPL;
}

EXPORT HRESULT OleCreatePropertyFrame(HWND owner, UINT x, UINT y, LPCWSTR caption, ULONG nobj, IUnknown **objs,
                                      ULONG npages, CLSID *pages, DWORD lcid, DWORD reserved, void *preserved)
{
    (void)owner; (void)x; (void)y; (void)caption; (void)nobj; (void)objs; (void)npages; (void)pages; (void)lcid;
    (void)reserved; (void)preserved;
    return E_NOTIMPL;
}

/* ---------------- phase 10: what Chromium delay-loads ---------------- */

#define TYPE_E_CANTLOADLIBRARY ((HRESULT)0x80029C4A)
#define DISP_E_TYPEMISMATCH    ((HRESULT)0x80020005)
#define DISP_E_OVERFLOW        ((HRESULT)0x8002000A)

/* no type libraries are registered (accessibility asks for oleacc's) */
EXPORT HRESULT LoadTypeLib(const WCHAR *file, void **out)
{
    (void)file;
    if (out) *out = NULL;
    return TYPE_E_CANTLOADLIBRARY;
}

EXPORT HRESULT LoadRegTypeLib(const GUID *lib, WORD major, WORD minor, DWORD lcid, void **out)
{
    (void)lib; (void)major; (void)minor; (void)lcid;
    if (out) *out = NULL;
    return TYPE_E_CANTLOADLIBRARY;
}

EXPORT HRESULT VarUI4FromStr(const WCHAR *s, DWORD lcid, ULONG flags, ULONG *out)
{
    (void)lcid; (void)flags;
    if (!s || !out) return E_INVALIDARG;
    while (*s == ' ' || *s == '\t') s++;
    if (*s == '+') s++;
    if (*s < '0' || *s > '9') return DISP_E_TYPEMISMATCH;
    unsigned long long v = 0;
    for (; *s >= '0' && *s <= '9'; s++) {
        v = v * 10 + (unsigned)(*s - '0');
        if (v > 0xFFFFFFFFull) return DISP_E_OVERFLOW;
    }
    while (*s == ' ' || *s == '\t') s++;
    if (*s) return DISP_E_TYPEMISMATCH;
    *out = (ULONG)v;
    return S_OK;
}

EXPORT HRESULT VarBstrCat(BSTR a, BSTR b, BSTR *out)
{
    if (!out) return E_INVALIDARG;
    UINT la = SysStringByteLen(a), lb = SysStringByteLen(b);
    BSTR r = bstr_alloc(la + lb);
    if (!r) return E_OUTOFMEMORY;
    if (la) memcpy(r, a, la);
    if (lb) memcpy((BYTE *)r + la, b, lb);
    *out = r;
    return S_OK;
}

/* ordinal comparison; VARCMP_LT 0, VARCMP_EQ 1, VARCMP_GT 2 */
EXPORT HRESULT VarBstrCmp(BSTR a, BSTR b, DWORD lcid, ULONG flags)
{
    (void)lcid;
    UINT la = SysStringLen(a), lb = SysStringLen(b);
    for (UINT i = 0; i < la && i < lb; i++) {
        WCHAR x = a[i], y = b[i];
        if (flags & 1) {                                /* NORM_IGNORECASE */
            if (x >= 'a' && x <= 'z') x -= 32;
            if (y >= 'a' && y <= 'z') y -= 32;
        }
        if (x != y) return x < y ? 0 : 2;
    }
    return la == lb ? 1 : la < lb ? 0 : 2;
}
