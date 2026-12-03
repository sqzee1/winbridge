/* process.c - processes, threads, TLS slots, errors, time.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "k32.h"

/* ---------------- errors ---------------- */

K32 DWORD GetLastError(void)       { return RtlGetLastWin32Error(); }
K32 void  SetLastError(DWORD err)  { RtlSetLastWin32Error(err); }

/* ---------------- process ---------------- */

K32 HANDLE GetCurrentProcess(void)   { return NtCurrentProcess(); }
K32 HANDLE GetCurrentThread(void)    { return NtCurrentThread(); }
K32 DWORD  GetCurrentProcessId(void) { return (DWORD)*(uint64_t *)(k32_teb() + 0x40); }
K32 DWORD  GetCurrentThreadId(void)  { return (DWORD)*(uint64_t *)(k32_teb() + 0x48); }

K32 __attribute__((noreturn)) void ExitProcess(UINT code)
{
    RtlExitUserProcess((NTSTATUS)code);
}

__declspec(dllimport) void WbReportExit(const char *how, NTSTATUS status);

K32 BOOL TerminateProcess(HANDLE process, UINT code)
{
    if (process == NtCurrentProcess()) WbReportExit("TerminateProcess", (NTSTATUS)code);
    NTSTATUS st = NtTerminateProcess(process, (NTSTATUS)code);
    return NT_SUCCESS(st) ? TRUE : k32_fail(st);
}

static WCHAR *cmdline_w(void)
{
    return ((UNICODE_STRING *)(k32_params() + PARAMS_COMMAND_LINE))->Buffer;
}

K32 LPWSTR GetCommandLineW(void) { return cmdline_w(); }

K32 LPSTR GetCommandLineA(void)
{
    static char *cached;
    if (!cached) cached = k32_w_to_a(cmdline_w());
    return cached;
}

/* ---------------- threads ---------------- */

K32 HANDLE CreateThread(LPSECURITY_ATTRIBUTES sa, SIZE_T stack, LPTHREAD_START_ROUTINE start,
                        LPVOID param, DWORD flags, LPDWORD tid)
{
    (void)sa;
    HANDLE h = NULL;
    NTSTATUS st = NtCreateThreadEx(&h, 0x1FFFFF, NULL, NtCurrentProcess(), (PVOID)start, param,
                                   (flags & CREATE_SUSPENDED) ? THREAD_CREATE_FLAGS_CREATE_SUSPENDED : 0,
                                   0, stack, 0, NULL);
    if (!NT_SUCCESS(st)) { k32_fail(st); return NULL; }
    if (tid) {
        THREAD_BASIC_INFORMATION tbi;
        *tid = NT_SUCCESS(NtQueryInformationThread(h, ThreadBasicInformation, &tbi, sizeof tbi, NULL))
             ? (DWORD)(uintptr_t)tbi.ClientId.UniqueThread : 0;
    }
    return h;
}

K32 __attribute__((noreturn)) void ExitThread(DWORD code)
{
    RtlExitUserThread((NTSTATUS)code);
}

K32 DWORD ResumeThread(HANDLE h)
{
    ULONG prev;
    NTSTATUS st = NtResumeThread(h, &prev);
    if (!NT_SUCCESS(st)) { k32_fail(st); return (DWORD)-1; }
    return prev;
}

K32 BOOL GetExitCodeThread(HANDLE h, LPDWORD code)
{
    THREAD_BASIC_INFORMATION tbi;
    NTSTATUS st = NtQueryInformationThread(h, ThreadBasicInformation, &tbi, sizeof tbi, NULL);
    if (!NT_SUCCESS(st)) return k32_fail(st);
    if (code) *code = (DWORD)tbi.ExitStatus;
    return TRUE;
}

K32 DWORD GetThreadId(HANDLE h)
{
    THREAD_BASIC_INFORMATION tbi;
    NTSTATUS st = NtQueryInformationThread(h, ThreadBasicInformation, &tbi, sizeof tbi, NULL);
    if (!NT_SUCCESS(st)) { k32_fail(st); return 0; }
    return (DWORD)(uintptr_t)tbi.ClientId.UniqueThread;
}

K32 void Sleep(DWORD ms)
{
    LARGE_INTEGER t;
    if (ms == INFINITE) { for (;;) NtDelayExecution(0, k32_timeout(0x7FFFFFFF, &t)); }
    NtDelayExecution(0, k32_timeout(ms, &t));
}

K32 DWORD SleepEx(DWORD ms, BOOL alertable)
{
    if (!alertable) { Sleep(ms); return 0; }
    LARGE_INTEGER t;
    NTSTATUS st;
    do st = NtDelayExecution(TRUE, k32_timeout(ms == INFINITE ? 0x7FFFFFFF : ms, &t));
    while (st != STATUS_USER_APC && ms == INFINITE);
    if (st == STATUS_USER_APC) { NtTestAlert(); return WAIT_IO_COMPLETION; }
    return 0;
}

K32 BOOL SwitchToThread(void)
{
    NtYieldExecution();
    return TRUE;
}

/* ---------------- dynamic TLS slots ---------------- */
/* 64 slots in the TEB, 1024 more in a lazily allocated expansion array. */

#define TLS_MINIMUM 64
#define TLS_EXPANSION 1024
static uint8_t tls_used[TLS_MINIMUM + TLS_EXPANSION];
static RTL_CRITICAL_SECTION tls_lock;
static volatile LONG tls_lock_ready;

static void tls_lock_init(void)
{
    if (__atomic_load_n(&tls_lock_ready, __ATOMIC_ACQUIRE) == 2) return;
    LONG expected = 0;
    if (__atomic_compare_exchange_n(&tls_lock_ready, &expected, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        RtlInitializeCriticalSection(&tls_lock);
        __atomic_store_n(&tls_lock_ready, 2, __ATOMIC_RELEASE);
    }
    while (__atomic_load_n(&tls_lock_ready, __ATOMIC_ACQUIRE) != 2) NtYieldExecution();
}

static PVOID *tls_slot(DWORD index, int create)
{
    if (index < TLS_MINIMUM) return (PVOID *)(k32_teb() + TEB_TLS_SLOTS) + index;
    if (index >= TLS_MINIMUM + TLS_EXPANSION) return NULL;
    PVOID **exp = (PVOID **)(k32_teb() + TEB_TLS_EXPANSION_SLOTS);
    if (!*exp) {
        if (!create) return NULL;
        *exp = RtlAllocateHeap(k32_heap(), HEAP_ZERO_MEMORY, TLS_EXPANSION * sizeof(PVOID));
        if (!*exp) return NULL;
    }
    return *exp + (index - TLS_MINIMUM);
}

K32 DWORD TlsAlloc(void)
{
    tls_lock_init();
    RtlEnterCriticalSection(&tls_lock);
    DWORD i;
    for (i = 0; i < TLS_MINIMUM + TLS_EXPANSION && tls_used[i]; i++) {}
    if (i < TLS_MINIMUM + TLS_EXPANSION) tls_used[i] = 1;
    RtlLeaveCriticalSection(&tls_lock);
    if (i == TLS_MINIMUM + TLS_EXPANSION) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return TLS_OUT_OF_INDEXES; }
    /* Windows clears the slot in all threads; we clear it in the caller
     * (other threads: TODO once there is a thread list in user mode) */
    PVOID *slot = tls_slot(i, 0);
    if (slot) *slot = NULL;
    return i;
}

K32 BOOL TlsFree(DWORD index)
{
    tls_lock_init();
    if (index >= TLS_MINIMUM + TLS_EXPANSION) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    RtlEnterCriticalSection(&tls_lock);
    BOOL ok = tls_used[index];
    tls_used[index] = 0;
    RtlLeaveCriticalSection(&tls_lock);
    if (!ok) SetLastError(ERROR_INVALID_PARAMETER);
    return ok;
}

K32 LPVOID TlsGetValue(DWORD index)
{
    PVOID *slot = tls_slot(index, 0);
    if (index >= TLS_MINIMUM + TLS_EXPANSION) { SetLastError(ERROR_INVALID_PARAMETER); return NULL; }
    SetLastError(ERROR_SUCCESS);     /* documented: callers check it when NULL is returned */
    return slot ? *slot : NULL;
}

K32 BOOL TlsSetValue(DWORD index, LPVOID value)
{
    PVOID *slot = tls_slot(index, 1);
    if (!slot) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    *slot = value;
    return TRUE;
}

/* ---------------- time ---------------- */

K32 BOOL QueryPerformanceCounter(LARGE_INTEGER *c)
{
    return NT_SUCCESS(NtQueryPerformanceCounter(c, NULL));
}

K32 BOOL QueryPerformanceFrequency(LARGE_INTEGER *f)
{
    LARGE_INTEGER c;
    return NT_SUCCESS(NtQueryPerformanceCounter(&c, f));
}

K32 ULONGLONG GetTickCount64(void)
{
    LARGE_INTEGER c, f;
    NtQueryPerformanceCounter(&c, &f);
    return (ULONGLONG)(c.QuadPart / (f.QuadPart / 1000));
}

K32 DWORD GetTickCount(void) { return (DWORD)GetTickCount64(); }
