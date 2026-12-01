/* critsec.c - RTL_CRITICAL_SECTION.
 *
 * Same algorithm family as Windows: LockCount starts at -1 and counts
 * (owner + waiters - 1); contention waits on an auto-reset event created
 * on first need. Recursive for the owning thread.
 *
 * Not yet: spinning before blocking (SpinCount is stored but unused),
 * DebugInfo chain.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "ntdll.h"

BOOLEAN RtlDllShutdownInProgress(void);
extern NTSTATUS wb_exit_status;     /* ntdll.c: the ExitProcess code */

static HANDLE get_event(PRTL_CRITICAL_SECTION cs)
{
    HANDLE ev = __atomic_load_n(&cs->LockSemaphore, __ATOMIC_ACQUIRE);
    if (ev) return ev;
    HANDLE mine;
    if (!NT_SUCCESS(NtCreateEvent(&mine, 0x1F0003, NULL, SynchronizationEvent, 0))) return NULL;
    HANDLE expected = NULL;
    if (__atomic_compare_exchange_n(&cs->LockSemaphore, &expected, mine, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return mine;
    NtClose(mine);           /* someone else won the race */
    return expected;
}

NTSTATUS RtlInitializeCriticalSectionEx(PRTL_CRITICAL_SECTION cs, ULONG spin, ULONG flags)
{
    (void)flags;
    cs->DebugInfo = NULL;
    cs->LockCount = -1;
    cs->RecursionCount = 0;
    cs->OwningThread = NULL;
    cs->LockSemaphore = NULL;
    cs->SpinCount = spin & 0x00FFFFFF;
    return STATUS_SUCCESS;
}

NTSTATUS RtlInitializeCriticalSectionAndSpinCount(PRTL_CRITICAL_SECTION cs, ULONG spin)
{
    return RtlInitializeCriticalSectionEx(cs, spin, 0);
}

NTSTATUS RtlInitializeCriticalSection(PRTL_CRITICAL_SECTION cs)
{
    return RtlInitializeCriticalSectionEx(cs, 0, 0);
}

NTSTATUS RtlDeleteCriticalSection(PRTL_CRITICAL_SECTION cs)
{
    if (cs->LockSemaphore) NtClose(cs->LockSemaphore);
    cs->LockSemaphore = NULL;
    cs->LockCount = -1;
    cs->RecursionCount = 0;
    cs->OwningThread = NULL;
    return STATUS_SUCCESS;
}

NTSTATUS RtlEnterCriticalSection(PRTL_CRITICAL_SECTION cs)
{
    HANDLE self = (HANDLE)(uintptr_t)nt_tid();

    if (__atomic_add_fetch(&cs->LockCount, 1, __ATOMIC_ACQ_REL) != 0) {
        if (cs->OwningThread == self) {          /* recursion: we already own it */
            cs->RecursionCount++;
            return STATUS_SUCCESS;
        }
        /* ExitProcess already stopped every other thread: the owner is gone for
           good, and Windows ends the process here instead of hanging */
        if (RtlDllShutdownInProgress()) NtTerminateProcess(NtCurrentProcess(), wb_exit_status);
        /* contended: the releasing thread signals the event exactly once for us */
        NtWaitForSingleObject(get_event(cs), 0, NULL);
    }
    cs->OwningThread = self;
    cs->RecursionCount = 1;
    return STATUS_SUCCESS;
}

BOOLEAN RtlTryEnterCriticalSection(PRTL_CRITICAL_SECTION cs)
{
    HANDLE self = (HANDLE)(uintptr_t)nt_tid();
    LONG expected = -1;
    if (__atomic_compare_exchange_n(&cs->LockCount, &expected, 0, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        cs->OwningThread = self;
        cs->RecursionCount = 1;
        return 1;
    }
    if (cs->OwningThread == self) {
        __atomic_add_fetch(&cs->LockCount, 1, __ATOMIC_ACQ_REL);
        cs->RecursionCount++;
        return 1;
    }
    return 0;
}

NTSTATUS RtlLeaveCriticalSection(PRTL_CRITICAL_SECTION cs)
{
    if (--cs->RecursionCount) {
        __atomic_sub_fetch(&cs->LockCount, 1, __ATOMIC_ACQ_REL);
        return STATUS_SUCCESS;
    }
    cs->OwningThread = NULL;
    if (__atomic_sub_fetch(&cs->LockCount, 1, __ATOMIC_ACQ_REL) >= 0)
        NtSetEvent(get_event(cs), NULL);      /* waiters exist: hand over to one */
    return STATUS_SUCCESS;
}
