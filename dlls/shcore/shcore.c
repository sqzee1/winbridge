/* shcore.c - per-monitor DPI on top of the host's awareness (NtUserWbDpi,
 * src/wbcore/win_dpi.c). One monitor: the primary output.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "wb/minidll.h"
#include "wb/guiinfo.h"

#define E_ACCESSDENIED ((HRESULT)0x80070005)

/* PROCESS_DPI_AWARENESS: 0 unaware, 1 system, 2 per monitor */
EXPORT HRESULT SetProcessDpiAwareness(int value)
{
    if (value < 0 || value > 2) return E_INVALIDARG;
    NTSTATUS st = NtUserWbDpi(WB_DPI_SET_PROCESS, (ULONG_PTR)value, NULL);
    if (st == (NTSTATUS)0xC0000022) return E_ACCESSDENIED;
    return NT_SUCCESS(st) ? S_OK : E_INVALIDARG;
}

EXPORT HRESULT GetProcessDpiAwareness(HANDLE process, int *value)
{
    (void)process;
    wb_dpi_info i;
    if (!value) return E_INVALIDARG;
    *value = NT_SUCCESS(NtUserWbDpi(WB_DPI_GET_PROCESS, 0, &i)) ? i.awareness : 0;
    return S_OK;
}

/* MDT_EFFECTIVE_DPI, MDT_ANGULAR_DPI, MDT_RAW_DPI: the effective one for all
 * (what the process sees: 96 when unaware, the system DPI when system aware) */
EXPORT HRESULT GetDpiForMonitor(HANDLE monitor, int type, UINT *x, UINT *y)
{
    (void)monitor;
    ULONG dpi = 96;
    if (!x || !y || type < 0 || type > 2) return E_INVALIDARG;
    NtUserWbDpi(WB_DPI_MONITOR, (ULONG_PTR)monitor, &dpi);
    *x = *y = dpi;
    return S_OK;
}

/* DEVICE_SCALE_FACTOR of the output, whatever the awareness */
EXPORT HRESULT GetScaleFactorForMonitor(HANDLE monitor, int *scale)
{
    (void)monitor;
    static const int steps[] = { 100, 120, 125, 140, 150, 160, 175, 180, 200, 225, 250, 300, 350, 400, 450, 500 };
    wb_screen_info si;
    if (!scale) return E_INVALIDARG;
    int pct = 100;
    if (NT_SUCCESS(NtUserWbGetScreenInfo(&si)))
        pct = si.scale120 >= 60 ? si.scale120 * 100 / 120 : si.scale > 0 ? si.scale * 100 : 100;
    int best = steps[0];
    for (unsigned i = 0; i < sizeof steps / sizeof steps[0]; i++) if (steps[i] <= pct) best = steps[i];
    *scale = best;
    return S_OK;
}
