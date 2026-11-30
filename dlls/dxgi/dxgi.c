/* dxgi.c - placeholder until DXVK (decision D3): no factories.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "wb/minidll.h"

EXPORT HRESULT CreateDXGIFactory(REFIID riid, void **out) { (void)riid; if (out) *out = NULL; return E_FAIL; }
EXPORT HRESULT CreateDXGIFactory1(REFIID riid, void **out) { return CreateDXGIFactory(riid, out); }
EXPORT HRESULT CreateDXGIFactory2(UINT flags, REFIID riid, void **out) { (void)flags; return CreateDXGIFactory(riid, out); }
