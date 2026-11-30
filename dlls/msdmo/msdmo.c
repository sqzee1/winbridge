/* msdmo.c - DirectX Media Object helpers (phase 8f): the DMO_MEDIA_TYPE
 * functions. No DMOs are registered, so DMOEnum finds nothing.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "wb/minidll.h"

IMPORT LPVOID CoTaskMemAlloc(SIZE_T);
IMPORT void   CoTaskMemFree(LPVOID);

typedef struct {
    GUID majortype, subtype;
    BOOL bFixedSizeSamples, bTemporalCompression;
    ULONG lSampleSize;
    GUID formattype;
    IUnknown *pUnk;
    ULONG cbFormat;
    BYTE *pbFormat;
} DMO_MEDIA_TYPE;

EXPORT HRESULT MoInitMediaType(DMO_MEDIA_TYPE *mt, DWORD format_size)
{
    if (!mt) return E_POINTER;
    memset(mt, 0, sizeof *mt);
    if (format_size) {
        mt->pbFormat = CoTaskMemAlloc(format_size);
        if (!mt->pbFormat) return E_OUTOFMEMORY;
        mt->cbFormat = format_size;
    }
    return S_OK;
}

EXPORT HRESULT MoFreeMediaType(DMO_MEDIA_TYPE *mt)
{
    if (!mt) return E_POINTER;
    if (mt->pUnk) { mt->pUnk->lpVtbl->Release(mt->pUnk); mt->pUnk = NULL; }
    CoTaskMemFree(mt->pbFormat);
    mt->pbFormat = NULL;
    mt->cbFormat = 0;
    return S_OK;
}

EXPORT HRESULT MoCreateMediaType(DMO_MEDIA_TYPE **out, DWORD format_size)
{
    if (!out) return E_POINTER;
    DMO_MEDIA_TYPE *mt = CoTaskMemAlloc(sizeof *mt);
    if (!mt) return E_OUTOFMEMORY;
    HRESULT hr = MoInitMediaType(mt, format_size);
    if (hr) { CoTaskMemFree(mt); return hr; }
    *out = mt;
    return S_OK;
}

EXPORT HRESULT MoDeleteMediaType(DMO_MEDIA_TYPE *mt)
{
    if (!mt) return E_POINTER;
    MoFreeMediaType(mt);
    CoTaskMemFree(mt);
    return S_OK;
}

EXPORT HRESULT MoCopyMediaType(DMO_MEDIA_TYPE *dst, const DMO_MEDIA_TYPE *src)
{
    if (!dst || !src) return E_POINTER;
    memcpy(dst, src, sizeof *dst);
    dst->pbFormat = NULL;
    if (src->cbFormat) {
        dst->pbFormat = CoTaskMemAlloc(src->cbFormat);
        if (!dst->pbFormat) return E_OUTOFMEMORY;
        memcpy(dst->pbFormat, src->pbFormat, src->cbFormat);
    }
    if (dst->pUnk) dst->pUnk->lpVtbl->AddRef(dst->pUnk);
    return S_OK;
}

EXPORT HRESULT MoDuplicateMediaType(DMO_MEDIA_TYPE **out, const DMO_MEDIA_TYPE *src)
{
    if (!out || !src) return E_POINTER;
    DMO_MEDIA_TYPE *mt = CoTaskMemAlloc(sizeof *mt);
    if (!mt) return E_OUTOFMEMORY;
    HRESULT hr = MoCopyMediaType(mt, src);
    if (hr) { CoTaskMemFree(mt); return hr; }
    *out = mt;
    return S_OK;
}

EXPORT HRESULT DMOEnum(REFGUID cat, DWORD flags, DWORD in_n, const void *in, DWORD out_n, const void *outt,
                       IUnknown **out)
{
    (void)cat; (void)flags; (void)in_n; (void)in; (void)out_n; (void)outt;
    if (!out) return E_POINTER;
    *out = NULL;
    return E_NOTIMPL;
}
