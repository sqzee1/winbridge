/* locks.c - the Win32 face of ntdll's SRW locks, condition variables,
 * run-once and address waits (most are forwarders in kernel32.def),
 * pointer encoding and fiber local storage.
 *
 * FLS here is thread local storage plus a callback per slot: the callback
 * runs for the slot's value when the thread ends (DLL_THREAD_DETACH of
 * kernel32) and when the slot is freed. There are no fibers yet, so one
 * thread means one fiber.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "k32.h"

#ifndef ERROR_TIMEOUT
#define ERROR_TIMEOUT 1460
#endif

DWORD  TlsAlloc(void);
BOOL   TlsFree(DWORD index);
LPVOID TlsGetValue(DWORD index);
BOOL   TlsSetValue(DWORD index, LPVOID value);

static BOOL timed(NTSTATUS st)
{
    if (st == STATUS_TIMEOUT) { SetLastError(ERROR_TIMEOUT); return FALSE; }
    return NT_SUCCESS(st) ? TRUE : k32_fail(st);
}

K32 BOOL SleepConditionVariableSRW(PRTL_CONDITION_VARIABLE cv, PRTL_SRWLOCK lock, DWORD ms, ULONG flags)
{
    LARGE_INTEGER t;
    return timed(RtlSleepConditionVariableSRW(cv, lock, k32_timeout(ms, &t), flags));
}

K32 BOOL SleepConditionVariableCS(PRTL_CONDITION_VARIABLE cv, PRTL_CRITICAL_SECTION cs, DWORD ms)
{
    LARGE_INTEGER t;
    return timed(RtlSleepConditionVariableCS(cv, cs, k32_timeout(ms, &t)));
}

K32 BOOL WaitOnAddress(volatile void *addr, PVOID cmp, SIZE_T size, DWORD ms)
{
    LARGE_INTEGER t;
    return timed(RtlWaitOnAddress(addr, cmp, size, k32_timeout(ms, &t)));
}

K32 BOOL InitOnceBeginInitialize(PRTL_RUN_ONCE once, DWORD flags, PBOOL pending, PVOID *context)
{
    NTSTATUS st = RtlRunOnceBeginInitialize(once, flags, context);
    if (st == STATUS_UNSUCCESSFUL && (flags & RTL_RUN_ONCE_CHECK_ONLY)) {
        *pending = TRUE;                            /* not done yet */
        return TRUE;
    }
    if (!NT_SUCCESS(st)) return k32_fail(st);
    *pending = st == STATUS_PENDING;
    return TRUE;
}

K32 BOOL InitOnceComplete(PRTL_RUN_ONCE once, DWORD flags, PVOID context)
{
    NTSTATUS st = RtlRunOnceComplete(once, flags, context);
    return NT_SUCCESS(st) ? TRUE : k32_fail(st);
}

K32 BOOL InitOnceExecuteOnce(PRTL_RUN_ONCE once, PRTL_RUN_ONCE_INIT_FN fn, PVOID param, PVOID *context)
{
    return NT_SUCCESS(RtlRunOnceExecuteOnce(once, fn, param, context));
}

/* No pointer obfuscation: an identity encoding is a valid one, and keeps
 * the values readable in a debugger. */
K32 PVOID EncodePointer(PVOID p)       { return p; }
K32 PVOID DecodePointer(PVOID p)       { return p; }
K32 PVOID EncodeSystemPointer(PVOID p) { return p; }
K32 PVOID DecodeSystemPointer(PVOID p) { return p; }

/* ---------------- fiber local storage ---------------- */

#define FLS_MAX 1088          /* TLS_MINIMUM + TLS_EXPANSION */
#define FLS_OUT_OF_INDEXES 0xFFFFFFFFu

typedef void (__stdcall *fls_callback)(PVOID);
static fls_callback fls_cb[FLS_MAX];
static volatile LONG fls_any;          /* some slot has a callback */

K32 DWORD FlsAlloc(fls_callback cb)
{
    DWORD i = TlsAlloc();
    if (i == 0xFFFFFFFFu) return FLS_OUT_OF_INDEXES;
    if (i >= FLS_MAX) { TlsFree(i); SetLastError(ERROR_NOT_ENOUGH_MEMORY); return FLS_OUT_OF_INDEXES; }
    fls_cb[i] = cb;
    if (cb) fls_any = 1;
    return i;
}

K32 BOOL FlsFree(DWORD i)
{
    if (i >= FLS_MAX) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    fls_callback cb = fls_cb[i];
    fls_cb[i] = NULL;
    if (cb) {
        PVOID v = TlsGetValue(i);
        if (v) { TlsSetValue(i, NULL); cb(v); }   /* other threads: not tracked yet */
    }
    return TlsFree(i);
}

K32 PVOID FlsGetValue(DWORD i)          { return TlsGetValue(i); }
K32 BOOL  FlsSetValue(DWORD i, PVOID v) { return TlsSetValue(i, v); }
K32 BOOL  IsThreadAFiber(void)
{
    void *f = *(void **)(k32_teb() + 0x20);         /* NtTib.FiberData; 0x1E00 = not a fiber */
    return f && f != (void *)(uintptr_t)0x1E00;
}

/* kernel32 DLL_THREAD_DETACH: run the callbacks of this thread's values */
void k32_fls_thread_detach(void)
{
    if (!fls_any) return;
    for (DWORD i = 0; i < FLS_MAX; i++) {
        fls_callback cb = fls_cb[i];
        if (!cb) continue;
        PVOID v = TlsGetValue(i);
        if (v) { TlsSetValue(i, NULL); cb(v); }
    }
}
