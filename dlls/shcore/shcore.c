/* shcore.c - per-monitor DPI: one 96-dpi monitor until phase 7c-4.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "wb/minidll.h"

#define E_ACCESSDENIED ((HRESULT)0x80070005)

static int awareness = -1;          /* not set yet */

EXPORT HRESULT SetProcessDpiAwareness(int value)
{
    if (value < 0 || value > 2) return E_INVALIDARG;
    if (awareness >= 0) return E_ACCESSDENIED;
    awareness = value;
    return S_OK;
}

EXPORT HRESULT GetProcessDpiAwareness(HANDLE process, int *value)
{
    (void)process;
    if (!value) return E_INVALIDARG;
    *value = awareness < 0 ? 0 : awareness;
    return S_OK;
}

EXPORT HRESULT GetDpiForMonitor(HANDLE monitor, int type, UINT *x, UINT *y)
{
    (void)monitor; (void)type;
    if (!x || !y) return E_INVALIDARG;
    *x = *y = 96;
    return S_OK;
}

EXPORT HRESULT GetScaleFactorForMonitor(HANDLE monitor, int *scale)
{
    (void)monitor;
    if (!scale) return E_INVALIDARG;
    *scale = 100;
    return S_OK;
}
