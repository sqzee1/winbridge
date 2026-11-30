/* evr.c - the Enhanced Video Renderer's exported helper (phase 8f). Video
 * samples need the Media Foundation pipeline mfplat does not have yet.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "wb/minidll.h"

EXPORT HRESULT MFCreateVideoSampleFromSurface(IUnknown *surface, void **out)
{
    (void)surface;
    if (!out) return E_POINTER;
    *out = NULL;
    return E_NOTIMPL;
}
