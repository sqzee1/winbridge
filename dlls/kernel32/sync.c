/* sync.c - handles, waits, events, mutexes, semaphores, critical sections.
 * Named objects need the wbserver (phase 6): a name makes these fail
 * with ERROR_CALL_NOT_IMPLEMENTED for now.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "k32.h"

K32 BOOL CloseHandle(HANDLE h)
{
    NTSTATUS st = NtClose(h);
    return NT_SUCCESS(st) ? TRUE : k32_fail(st);
}

static DWORD wait_result(NTSTATUS st)
{
    if (st == STATUS_TIMEOUT) return WAIT_TIMEOUT;
    if (NT_SUCCESS(st)) return (DWORD)st;   /* WAIT_OBJECT_0 + i / WAIT_ABANDONED + i */
    k32_fail(st);
    return WAIT_FAILED;
}

K32 DWORD WaitForSingleObjectEx(HANDLE h, DWORD ms, BOOL alertable)
{
    LARGE_INTEGER t;
    return wait_result(NtWaitForSingleObject(h, (BOOLEAN)!!alertable, k32_timeout(ms, &t)));
}

K32 DWORD WaitForSingleObject(HANDLE h, DWORD ms)
{
    return WaitForSingleObjectEx(h, ms, FALSE);
}

K32 DWORD WaitForMultipleObjectsEx(DWORD n, const HANDLE *hs, BOOL all, DWORD ms, BOOL alertable)
{
    LARGE_INTEGER t;
    return wait_result(NtWaitForMultipleObjects(n, (PHANDLE)hs, all ? WaitAll : WaitAny,
                                                (BOOLEAN)!!alertable, k32_timeout(ms, &t)));
}

K32 DWORD WaitForMultipleObjects(DWORD n, const HANDLE *hs, BOOL all, DWORD ms)
{
    return WaitForMultipleObjectsEx(n, hs, all, ms, FALSE);
}

/* ---------------- events ---------------- */

static HANDLE create_event(BOOL manual, BOOL initial, int named)
{
    if (named) { SetLastError(120); return NULL; }   /* ERROR_CALL_NOT_IMPLEMENTED until wbserver */
    HANDLE h;
    NTSTATUS st = NtCreateEvent(&h, 0x1F0003, NULL, manual ? NotificationEvent : SynchronizationEvent, (BOOLEAN)!!initial);
    if (!NT_SUCCESS(st)) { k32_fail(st); return NULL; }
    SetLastError(ERROR_SUCCESS);
    return h;
}

K32 HANDLE CreateEventW(LPSECURITY_ATTRIBUTES sa, BOOL manual, BOOL initial, LPCWSTR name)
{
    (void)sa;
    return create_event(manual, initial, name && *name);
}

K32 HANDLE CreateEventA(LPSECURITY_ATTRIBUTES sa, BOOL manual, BOOL initial, LPCSTR name)
{
    (void)sa;
    return create_event(manual, initial, name && *name);
}

K32 HANDLE CreateEventExW(LPSECURITY_ATTRIBUTES sa, LPCWSTR name, DWORD flags, DWORD access)
{
    (void)sa; (void)access;
    return create_event(flags & CREATE_EVENT_MANUAL_RESET, flags & CREATE_EVENT_INITIAL_SET, name && *name);
}

K32 BOOL SetEvent(HANDLE h)
{
    NTSTATUS st = NtSetEvent(h, NULL);
    return NT_SUCCESS(st) ? TRUE : k32_fail(st);
}

K32 BOOL ResetEvent(HANDLE h)
{
    NTSTATUS st = NtResetEvent(h, NULL);
    return NT_SUCCESS(st) ? TRUE : k32_fail(st);
}

/* ---------------- mutexes ---------------- */

static HANDLE create_mutex(BOOL owner, int named)
{
    if (named) { SetLastError(120); return NULL; }
    HANDLE h;
    NTSTATUS st = NtCreateMutant(&h, 0x1F0001, NULL, (BOOLEAN)!!owner);
    if (!NT_SUCCESS(st)) { k32_fail(st); return NULL; }
    SetLastError(ERROR_SUCCESS);
    return h;
}

K32 HANDLE CreateMutexW(LPSECURITY_ATTRIBUTES sa, BOOL owner, LPCWSTR name) { (void)sa; return create_mutex(owner, name && *name); }
K32 HANDLE CreateMutexA(LPSECURITY_ATTRIBUTES sa, BOOL owner, LPCSTR name)  { (void)sa; return create_mutex(owner, name && *name); }

K32 BOOL ReleaseMutex(HANDLE h)
{
    NTSTATUS st = NtReleaseMutant(h, NULL);
    return NT_SUCCESS(st) ? TRUE : k32_fail(st);
}

/* ---------------- semaphores ---------------- */

static HANDLE create_semaphore(LONG initial, LONG max, int named)
{
    if (named) { SetLastError(120); return NULL; }
    HANDLE h;
    NTSTATUS st = NtCreateSemaphore(&h, 0x1F0003, NULL, initial, max);
    if (!NT_SUCCESS(st)) { k32_fail(st); return NULL; }
    SetLastError(ERROR_SUCCESS);
    return h;
}

K32 HANDLE CreateSemaphoreW(LPSECURITY_ATTRIBUTES sa, LONG initial, LONG max, LPCWSTR name) { (void)sa; return create_semaphore(initial, max, name && *name); }
K32 HANDLE CreateSemaphoreA(LPSECURITY_ATTRIBUTES sa, LONG initial, LONG max, LPCSTR name)  { (void)sa; return create_semaphore(initial, max, name && *name); }

K32 BOOL ReleaseSemaphore(HANDLE h, LONG count, PLONG previous)
{
    NTSTATUS st = NtReleaseSemaphore(h, count, previous);
    return NT_SUCCESS(st) ? TRUE : k32_fail(st);
}

/* ---------------- critical sections ----------------
 * Enter/Leave/Delete/Initialize are forwarded to ntdll in kernel32.def.
 * These two need a BOOL (32-bit) result or extra validation. */

K32 BOOL TryEnterCriticalSection(LPCRITICAL_SECTION cs)
{
    return RtlTryEnterCriticalSection(cs) ? TRUE : FALSE;
}

K32 BOOL InitializeCriticalSectionAndSpinCount(LPCRITICAL_SECTION cs, DWORD spin)
{
    RtlInitializeCriticalSectionAndSpinCount(cs, spin);
    return TRUE;
}

K32 BOOL InitializeCriticalSectionEx(LPCRITICAL_SECTION cs, DWORD spin, DWORD flags)
{
    RtlInitializeCriticalSectionEx(cs, spin, flags);
    return TRUE;
}
