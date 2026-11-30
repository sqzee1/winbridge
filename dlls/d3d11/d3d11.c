/* d3d11.c - placeholder until DXVK (decision D3): device creation fails,
 * so applications take their non-Direct3D paths (Qt picks OpenGL or raster).
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "wb/minidll.h"

EXPORT HRESULT D3D11CreateDevice(void *adapter, UINT type, HANDLE soft, UINT flags, const void *levels, UINT nlevels,
                                 UINT sdk, void **device, void *level, void **context)
{
    (void)adapter; (void)type; (void)soft; (void)flags; (void)levels; (void)nlevels; (void)sdk; (void)level;
    if (device) *device = NULL;
    if (context) *context = NULL;
    return E_FAIL;
}

EXPORT HRESULT D3D11CreateDeviceAndSwapChain(void *adapter, UINT type, HANDLE soft, UINT flags, const void *levels,
                                             UINT nlevels, UINT sdk, const void *desc, void **swapchain, void **device,
                                             void *level, void **context)
{
    (void)desc;
    if (swapchain) *swapchain = NULL;
    return D3D11CreateDevice(adapter, type, soft, flags, levels, nlevels, sdk, device, level, context);
}
