/* ntdll.c - process and thread entry points of WinBridge ntdll.dll.
 *
 * Contract with the winbridge launcher (host):
 *   __wb_gate            host writes the gate address here before anything runs
 *   __wb_config          host writes runtime flags (debug, allow missing imports)
 *   LdrInitializeThunk   main thread enters here with rcx = PEB
 *   RtlUserThreadStart   every new thread enters here with (start, arg)
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "ntdll.h"
#include "wb/context.h"

void *__wb_gate = 0;
wb_config __wb_config = { 1, 0 };

/* Process start: create the process heap and loader lock, load the
 * program's DLLs, run initializers, then call the exe entry point. */
void LdrInitializeThunk(void *peb)
{
    uint8_t *p = peb;
    HANDLE heap = RtlCreateHeap(HEAP_GROWABLE, NULL, 0, 0, NULL, NULL);
    if (!heap) NtTerminateProcess(NtCurrentProcess(), STATUS_NO_MEMORY);
    *(HANDLE *)(p + PEB_PROCESS_HEAP_OFF) = heap;

    RtlInitializeCriticalSection(&wb_loader_lock);
    *(RTL_CRITICAL_SECTION **)(p + PEB_LOADER_LOCK) = &wb_loader_lock;

    NTSTATUS st = wb_ldr_init_process();
    if (!NT_SUCCESS(st)) {
        wb_dbg("ntdll: process initialization failed (0x%x)\n", (unsigned)st);
        NtTerminateProcess(NtCurrentProcess(), st);
    }

    int (*entry)(void *) = (int (*)(void *))wb_ldr_exe_entry();
    RtlExitUserThread(entry(peb));
}

/* Thread start: static TLS + DLL_THREAD_ATTACH, then the start routine. */
void RtlUserThreadStart(void *start, void *arg)
{
    if (!NT_SUCCESS(wb_tls_alloc_thread())) RtlExitUserThread(STATUS_NO_MEMORY);
    wb_ldr_thread_attach();
    ULONG (*fn)(void *) = (ULONG (*)(void *))start;
    RtlExitUserThread((NTSTATUS)fn(arg));
}

void RtlExitUserThread(NTSTATUS status)
{
    wb_ldr_thread_detach();
    wb_tls_free_thread();
    NtTerminateThread(NtCurrentThread(), status);
    for (;;) {}
}

NTSTATUS wb_exit_status;

void RtlCaptureContext(PCONTEXT ctx);
void wb_backtrace(PCONTEXT ctx);

/* WB_DEBUG: who ends the process with an error code (also used by
 * kernel32's TerminateProcess on the current process). */
void WbReportExit(const char *how, NTSTATUS status)
{
    if (!status || ((uint32_t)status == 1 && !(__wb_config.flags & WB_CFG_DEBUG))) return;
    static CONTEXT c;
    RtlCaptureContext(&c);
    wb_dbg("ntdll: %s(0x%x) (thread %u)\n", how, (unsigned)status, nt_tid());
    wb_backtrace(&c);
}

void RtlExitUserProcess(NTSTATUS status)
{
    WbReportExit("ExitProcess", status);
    RtlEnterCriticalSection(&wb_loader_lock);
    wb_exit_status = status;
    NtTerminateProcess(NULL, status);      /* all other threads stop for good */
    wb_ldr_process_detach();
    NtTerminateProcess(NtCurrentProcess(), status);
    for (;;) {}
}

/* DLL entry: real ntdll's is never called; kept trivial. */
int __stdcall DllMainCRTStartup(void *module, uint32_t reason, void *reserved)
{
    (void)module; (void)reason; (void)reserved;
    return 1;
}

/* User APCs: the host keeps the queue (src/wbcore/thread_ctl.c); an
 * alertable wait returns STATUS_USER_APC and the caller runs them here. */
NTSTATUS NtTestAlert(void)
{
    void *apc[4];
    while (NtWbDequeueApc(apc) == STATUS_SUCCESS) {
        void (*fn)(void *, void *, void *) = (void (*)(void *, void *, void *))apc[0];
        fn(apc[1], apc[2], apc[3]);
    }
    return STATUS_SUCCESS;
}
