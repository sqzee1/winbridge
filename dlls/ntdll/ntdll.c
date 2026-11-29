/* ntdll.c - WinBridge ntdll.dll (PE side).
 *
 * Phase 2 contents: the NT service stubs (generated, ntdll_stubs.S) and
 * the gate pointer they jump through. The host loader fills __wb_gate
 * right after mapping this DLL, before any other code runs.
 *
 * Later phases add here what real ntdll holds in user mode: the loader
 * (Ldr*), heap, Rtl* runtime, exception dispatch and unwinding.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "wb/nttypes.h"

void *__wb_gate = 0;

/* DLL entry. Real ntdll has none worth calling; kept trivial. */
int __stdcall DllMainCRTStartup(void *module, uint32_t reason, void *reserved)
{
    (void)module; (void)reason; (void)reserved;
    return 1;
}
