/* mfplat.c - Media Foundation platform, without a pipeline (phase 8f).
 *
 * MFStartup works and MFTEnumEx finds no transforms, which is how a
 * Windows without codecs looks: programs that enumerate encoders and
 * decoders before using them (Studio's video capture, Chromium's media
 * stack) fall back to their own. Memory buffers are real; attribute
 * stores, media types, samples and the DXGI device manager answer
 * E_NOTIMPL until a target needs a real pipeline.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "wb/minidll.h"

typedef uint32_t UINT32;

#define MF_E_BAD_STARTUP_VERSION ((HRESULT)0xC00D36E3)
#define MF_E_INVALIDREQUEST      ((HRESULT)0xC00D36B2)

#define InterlockedIncrement(p) __atomic_add_fetch((p), 1, __ATOMIC_SEQ_CST)
#define InterlockedDecrement(p) __atomic_sub_fetch((p), 1, __ATOMIC_SEQ_CST)

static const IID IID_IUnknown_     = OLE_IID(0x00000000);
static const IID IID_IMFMediaBuffer = { 0x045FA593, 0x8799, 0x42B8, { 0xBC, 0x8D, 0x89, 0x68, 0xC6, 0x45, 0x35, 0x07 } };

static LONG started;

EXPORT HRESULT MFStartup(ULONG version, DWORD flags)
{
    (void)flags;
    if ((version >> 16) != 1 && (version >> 16) != 2) return MF_E_BAD_STARTUP_VERSION;
    InterlockedIncrement(&started);
    return S_OK;
}

EXPORT HRESULT MFShutdown(void)
{
    if (__atomic_load_n(&started, __ATOMIC_ACQUIRE) > 0) InterlockedDecrement(&started);
    return S_OK;
}

EXPORT HRESULT MFTEnumEx(GUID category, UINT32 flags, const void *in, const void *out, void ***activates, UINT32 *count)
{
    (void)category; (void)flags; (void)in; (void)out;
    if (!activates || !count) return E_POINTER;
    *activates = NULL;
    *count = 0;
    return S_OK;
}

EXPORT HRESULT MFTEnum(GUID category, UINT32 flags, const void *in, const void *out, void *attrs, CLSID **clsids,
                       UINT32 *count)
{
    (void)category; (void)flags; (void)in; (void)out; (void)attrs;
    if (!clsids || !count) return E_POINTER;
    *clsids = NULL;
    *count = 0;
    return S_OK;
}

/* ---------------- IMFMediaBuffer ---------------- */

typedef struct {
    const void *const *vt;
    LONG  refs;
    DWORD max, cur;
    BYTE *data;                 /* aligned inside raw */
    void *raw;
    LONG  locks;
} membuf;

static HRESULT mb_qi(void *s, REFIID iid, void **out)
{
    if (!out) return E_POINTER;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_IMFMediaBuffer)) {
        *out = s;
        InterlockedIncrement(&((membuf *)s)->refs);
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG mb_addref(void *s) { return (ULONG)InterlockedIncrement(&((membuf *)s)->refs); }
static ULONG mb_release(void *s)
{
    membuf *b = s;
    LONG r = InterlockedDecrement(&b->refs);
    if (!r) { heap_free(b->raw); heap_free(b); }
    return (ULONG)r;
}
static HRESULT mb_Lock(void *s, BYTE **data, DWORD *max, DWORD *cur)
{
    membuf *b = s;
    if (!data) return E_POINTER;
    InterlockedIncrement(&b->locks);
    *data = b->data;
    if (max) *max = b->max;
    if (cur) *cur = b->cur;
    return S_OK;
}
static HRESULT mb_Unlock(void *s)
{
    membuf *b = s;
    if (__atomic_load_n(&b->locks, __ATOMIC_ACQUIRE) <= 0) return MF_E_INVALIDREQUEST;
    InterlockedDecrement(&b->locks);
    return S_OK;
}
static HRESULT mb_GetCurrentLength(void *s, DWORD *n) { if (!n) return E_POINTER; *n = ((membuf *)s)->cur; return S_OK; }
static HRESULT mb_SetCurrentLength(void *s, DWORD n)
{
    membuf *b = s;
    if (n > b->max) return E_INVALIDARG;
    b->cur = n;
    return S_OK;
}
static HRESULT mb_GetMaxLength(void *s, DWORD *n) { if (!n) return E_POINTER; *n = ((membuf *)s)->max; return S_OK; }

static const void *const mb_vtbl[] = {
    mb_qi, mb_addref, mb_release, mb_Lock, mb_Unlock, mb_GetCurrentLength, mb_SetCurrentLength, mb_GetMaxLength,
};

static HRESULT new_buffer(DWORD max, DWORD align, void **out)
{
    if (!out) return E_POINTER;
    *out = NULL;
    membuf *b = heap_zalloc(sizeof *b);
    if (!b) return E_OUTOFMEMORY;
    b->raw = heap_zalloc((SIZE_T)max + align + 1);
    if (!b->raw) { heap_free(b); return E_OUTOFMEMORY; }
    b->data = (BYTE *)(((ULONG_PTR)b->raw + align) & ~(ULONG_PTR)align);
    b->vt = mb_vtbl;
    b->refs = 1;
    b->max = max;
    *out = b;
    return S_OK;
}

EXPORT HRESULT MFCreateMemoryBuffer(DWORD max, void **out) { return new_buffer(max, 15, out); }

EXPORT HRESULT MFCreateAlignedMemoryBuffer(DWORD max, DWORD align, void **out)
{
    if (align & (align + 1)) return E_INVALIDARG;            /* MF_*_BYTE_ALIGNMENT: 2^n - 1 */
    return new_buffer(max, align < 15 ? 15 : align, out);
}

/* ---------------- not yet ---------------- */

EXPORT HRESULT MFCreateAttributes(void **out, UINT32 size) { (void)size; if (!out) return E_POINTER; *out = NULL; return E_NOTIMPL; }
EXPORT HRESULT MFCreateMediaType(void **out) { if (!out) return E_POINTER; *out = NULL; return E_NOTIMPL; }
EXPORT HRESULT MFCreateSample(void **out) { if (!out) return E_POINTER; *out = NULL; return E_NOTIMPL; }

EXPORT HRESULT MFCreateDXGIDeviceManager(UINT *token, void **out)
{
    if (!token || !out) return E_POINTER;
    *token = 0;
    *out = NULL;
    return E_NOTIMPL;
}

EXPORT HRESULT MFCreateDXGISurfaceBuffer(REFIID iid, IUnknown *surface, UINT index, BOOL bottom_up, void **out)
{
    (void)iid; (void)surface; (void)index; (void)bottom_up;
    if (!out) return E_POINTER;
    *out = NULL;
    return E_NOTIMPL;
}
