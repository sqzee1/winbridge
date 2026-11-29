/* ldr_dll.c - test DLL: static TLS + TLS callback, DllMain counters,
 * exports by name and by ordinal, a forwarder (see ldr_dll.def).
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "testlib.h"

TESTLIB_CRT

static void NTAPI tls_callback(PVOID h, DWORD reason, PVOID r);
static PIMAGE_TLS_CALLBACK tls_callbacks[] = { tls_callback, NULL };
TESTLIB_TLS_DIRECTORY(tls_callbacks)

__attribute__((section(".tls$B"))) int tls_value = 1234;

static volatile LONG counters[4];   /* process attach, thread attach, thread detach, tls cb attach */

static void NTAPI tls_callback(PVOID h, DWORD reason, PVOID r)
{
    (void)h; (void)r;
    if (reason == DLL_PROCESS_ATTACH) counters[3]++;
}

BOOL WINAPI DllMainCRTStartup(HINSTANCE h, DWORD reason, LPVOID reserved)
{
    (void)h;
    switch (reason) {
    case DLL_PROCESS_ATTACH: counters[0]++; break;
    case DLL_THREAD_ATTACH:  __atomic_add_fetch(&counters[1], 1, __ATOMIC_SEQ_CST); break;
    case DLL_THREAD_DETACH:  __atomic_add_fetch(&counters[2], 1, __ATOMIC_SEQ_CST); break;
    case DLL_PROCESS_DETACH:
        t_out(reserved ? "ldr_dll: process detach (process exiting)\n" : "ldr_dll: process detach (FreeLibrary)\n");
        break;
    }
    return TRUE;
}

int  dll_add(int a, int b) { return a + b; }
int  dll_mul(int a, int b) { return a * b; }
int  dll_get_tls(void)     { return *TESTLIB_TLS_PTR(tls_value); }
void dll_set_tls(int v)    { *TESTLIB_TLS_PTR(tls_value) = v; }
LONG dll_counter(int i)    { return counters[i]; }
