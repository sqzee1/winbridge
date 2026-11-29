/* ldr_dll2.c - DLL loaded only at runtime (LoadLibrary/FreeLibrary test).
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "testlib.h"

TESTLIB_CRT

BOOL WINAPI DllMainCRTStartup(HINSTANCE h, DWORD reason, LPVOID reserved)
{
    (void)h; (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) t_out("ldr_dll2: attach\n");
    if (reason == DLL_PROCESS_DETACH) t_out("ldr_dll2: detach\n");
    return TRUE;
}

__declspec(dllexport) int dll2_value(void) { return 42; }
