/* locks.c - address waits, SRW locks, condition variables, run-once, SLists.
 *
 * Everything that blocks goes through RtlWaitOnAddress, built on the
 * host futex services (NtWbFutexWait/NtWbFutexWake). Addresses of any
 * size hash onto 256 32-bit sequence words: a waiter reads its bucket's
 * sequence BEFORE comparing the value, a waker bumps the sequence and
 * wakes the bucket, so a wake between the compare and the sleep is never
 * lost. Waking a bucket wakes every waiter in it (spurious wakeups are
 * allowed by the API), which also makes WakeAddressSingle a WakeAll.
 *
 * SRW lock word: bit 0 exclusive owner, bit 1 waiters, bits 2+ shared
 * count. Waiters reset bit 1 before sleeping; every release that clears
 * it wakes everyone and the losers sleep again. Writers waiting block new
 * readers, so readers cannot starve a writer. Not fair, as on Windows.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "ntdll.h"

/* ---------------- address waits ---------------- */

#define WAIT_BUCKETS 256

static struct {
    volatile uint32_t seq;
    volatile uint32_t waiters;
} __attribute__((aligned(64))) buckets[WAIT_BUCKETS];

static unsigned bucket_of(const volatile void *addr)
{
    uintptr_t a = (uintptr_t)addr;
    return (unsigned)((a >> 3) ^ (a >> 11) ^ (a >> 19)) % WAIT_BUCKETS;
}

static int same(const volatile void *addr, const void *cmp, SIZE_T size)
{
    switch (size) {
    case 1: return *(const volatile uint8_t *)addr == *(const uint8_t *)cmp;
    case 2: return *(const volatile uint16_t *)addr == *(const uint16_t *)cmp;
    case 4: return *(const volatile uint32_t *)addr == *(const uint32_t *)cmp;
    default: return *(const volatile uint64_t *)addr == *(const uint64_t *)cmp;
    }
}

NTSTATUS RtlWaitOnAddress(const volatile void *addr, const void *cmp, SIZE_T size, const LARGE_INTEGER *timeout)
{
    if (size != 1 && size != 2 && size != 4 && size != 8) return STATUS_INVALID_PARAMETER;
    unsigned b = bucket_of(addr);
    uint32_t seq = __atomic_load_n(&buckets[b].seq, __ATOMIC_SEQ_CST);
    if (!same(addr, cmp, size)) return STATUS_SUCCESS;
    __atomic_add_fetch(&buckets[b].waiters, 1, __ATOMIC_SEQ_CST);
    NTSTATUS st = STATUS_SUCCESS;
    if (same(addr, cmp, size))
        st = NtWbFutexWait((PVOID)&buckets[b].seq, seq, (PLARGE_INTEGER)timeout);
    __atomic_sub_fetch(&buckets[b].waiters, 1, __ATOMIC_SEQ_CST);
    return st == STATUS_TIMEOUT ? STATUS_TIMEOUT : STATUS_SUCCESS;
}

void RtlWakeAddressAll(const volatile void *addr)
{
    unsigned b = bucket_of(addr);
    __atomic_add_fetch(&buckets[b].seq, 1, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&buckets[b].waiters, __ATOMIC_SEQ_CST))
        NtWbFutexWake((PVOID)&buckets[b].seq, 0x7FFFFFFF);
}

void RtlWakeAddressSingle(const volatile void *addr)
{
    RtlWakeAddressAll(addr);    /* other bucket users may share the word */
}

/* ---------------- SRW locks ---------------- */

#define SRW_EXCL   1
#define SRW_WAIT   2
#define SRW_SHARED 4

static inline uintptr_t *srw_word(PRTL_SRWLOCK l) { return (uintptr_t *)&l->Ptr; }

static int cas(uintptr_t *p, uintptr_t old, uintptr_t val)
{
    return __atomic_compare_exchange_n(p, &old, val, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
}

static void srw_sleep(uintptr_t *w, uintptr_t v)
{
    if (!(v & SRW_WAIT)) {
        if (!cas(w, v, v | SRW_WAIT)) return;      /* changed: retry the caller's loop */
        v |= SRW_WAIT;
    }
    RtlWaitOnAddress(w, &v, sizeof(v), NULL);
}

void RtlInitializeSRWLock(PRTL_SRWLOCK l) { l->Ptr = NULL; }

BOOLEAN RtlTryAcquireSRWLockExclusive(PRTL_SRWLOCK l)
{
    uintptr_t *w = srw_word(l);
    uintptr_t v = __atomic_load_n(w, __ATOMIC_RELAXED);
    return !(v & ~(uintptr_t)SRW_WAIT) && cas(w, v, v | SRW_EXCL);
}

void RtlAcquireSRWLockExclusive(PRTL_SRWLOCK l)
{
    uintptr_t *w = srw_word(l);
    for (int spin = 0;; spin++) {
        uintptr_t v = __atomic_load_n(w, __ATOMIC_RELAXED);
        if (!(v & ~(uintptr_t)SRW_WAIT)) {
            if (cas(w, v, v | SRW_EXCL)) return;
            continue;
        }
        if (spin < 64) { __builtin_ia32_pause(); continue; }
        srw_sleep(w, v);
    }
}

void RtlReleaseSRWLockExclusive(PRTL_SRWLOCK l)
{
    uintptr_t *w = srw_word(l);
    if (__atomic_exchange_n(w, 0, __ATOMIC_RELEASE) & SRW_WAIT) RtlWakeAddressAll(w);
}

static int shared_ok(uintptr_t v)
{
    /* no writer, and no one waiting unless the lock is momentarily free */
    return !(v & SRW_EXCL) && (!(v & SRW_WAIT) || v == SRW_WAIT);
}

BOOLEAN RtlTryAcquireSRWLockShared(PRTL_SRWLOCK l)
{
    uintptr_t *w = srw_word(l);
    for (;;) {
        uintptr_t v = __atomic_load_n(w, __ATOMIC_RELAXED);
        if (!shared_ok(v)) return 0;
        if (cas(w, v, v + SRW_SHARED)) return 1;
    }
}

void RtlAcquireSRWLockShared(PRTL_SRWLOCK l)
{
    uintptr_t *w = srw_word(l);
    for (int spin = 0;; spin++) {
        uintptr_t v = __atomic_load_n(w, __ATOMIC_RELAXED);
        if (shared_ok(v)) {
            if (cas(w, v, v + SRW_SHARED)) return;
            continue;
        }
        if (spin < 64) { __builtin_ia32_pause(); continue; }
        srw_sleep(w, v);
    }
}

void RtlReleaseSRWLockShared(PRTL_SRWLOCK l)
{
    uintptr_t *w = srw_word(l);
    uintptr_t v = __atomic_sub_fetch(w, SRW_SHARED, __ATOMIC_RELEASE);
    if (v == SRW_WAIT && cas(w, SRW_WAIT, 0)) RtlWakeAddressAll(w);
}

/* ---------------- condition variables ----------------
 * The word is a wake counter: a sleeper samples it while still holding
 * the lock, so a wake issued after the unlock always changes it. */

void RtlInitializeConditionVariable(PRTL_CONDITION_VARIABLE cv) { cv->Ptr = NULL; }

void RtlWakeConditionVariable(PRTL_CONDITION_VARIABLE cv)
{
    __atomic_add_fetch((uintptr_t *)&cv->Ptr, 1, __ATOMIC_SEQ_CST);
    RtlWakeAddressSingle(&cv->Ptr);
}

void RtlWakeAllConditionVariable(PRTL_CONDITION_VARIABLE cv)
{
    __atomic_add_fetch((uintptr_t *)&cv->Ptr, 1, __ATOMIC_SEQ_CST);
    RtlWakeAddressAll(&cv->Ptr);
}

NTSTATUS RtlSleepConditionVariableSRW(PRTL_CONDITION_VARIABLE cv, PRTL_SRWLOCK l, const LARGE_INTEGER *timeout, ULONG flags)
{
    uintptr_t seq = __atomic_load_n((uintptr_t *)&cv->Ptr, __ATOMIC_SEQ_CST);
    int shared = flags & RTL_CONDITION_VARIABLE_LOCKMODE_SHARED;
    if (shared) RtlReleaseSRWLockShared(l); else RtlReleaseSRWLockExclusive(l);
    NTSTATUS st = RtlWaitOnAddress(&cv->Ptr, &seq, sizeof(seq), timeout);
    if (shared) RtlAcquireSRWLockShared(l); else RtlAcquireSRWLockExclusive(l);
    return st;
}

NTSTATUS RtlSleepConditionVariableCS(PRTL_CONDITION_VARIABLE cv, PRTL_CRITICAL_SECTION cs, const LARGE_INTEGER *timeout)
{
    uintptr_t seq = __atomic_load_n((uintptr_t *)&cv->Ptr, __ATOMIC_SEQ_CST);
    RtlLeaveCriticalSection(cs);
    NTSTATUS st = RtlWaitOnAddress(&cv->Ptr, &seq, sizeof(seq), timeout);
    RtlEnterCriticalSection(cs);
    return st;
}

/* ---------------- run once ----------------
 * Low 2 bits of the word: 0 not started, 1 synchronous init running,
 * 3 asynchronous inits running, 2 done (the context is the rest). */

#define ONCE_RUNNING 1
#define ONCE_DONE    2
#define ONCE_ASYNC   3

void RtlRunOnceInitialize(PRTL_RUN_ONCE once) { once->Ptr = NULL; }

NTSTATUS RtlRunOnceBeginInitialize(PRTL_RUN_ONCE once, ULONG flags, PVOID *context)
{
    uintptr_t *w = (uintptr_t *)&once->Ptr;
    if (flags & ~(RTL_RUN_ONCE_CHECK_ONLY | RTL_RUN_ONCE_ASYNC)) return STATUS_INVALID_PARAMETER;
    for (;;) {
        uintptr_t v = __atomic_load_n(w, __ATOMIC_ACQUIRE);
        if ((v & 3) == ONCE_DONE) {
            if (context) *context = (PVOID)(v & ~(uintptr_t)3);
            return STATUS_SUCCESS;
        }
        if (flags & RTL_RUN_ONCE_CHECK_ONLY) return STATUS_UNSUCCESSFUL;
        if (flags & RTL_RUN_ONCE_ASYNC) {
            if (v == ONCE_ASYNC) return STATUS_PENDING;
            if (v == 0) { if (cas(w, 0, ONCE_ASYNC)) return STATUS_PENDING; continue; }
            return STATUS_INVALID_PARAMETER;        /* a synchronous init is running */
        }
        if (v == 0) { if (cas(w, 0, ONCE_RUNNING)) return STATUS_PENDING; continue; }
        if (v == ONCE_ASYNC) return STATUS_INVALID_PARAMETER;
        RtlWaitOnAddress(w, &v, sizeof(v), NULL);
    }
}

NTSTATUS RtlRunOnceComplete(PRTL_RUN_ONCE once, ULONG flags, PVOID context)
{
    uintptr_t *w = (uintptr_t *)&once->Ptr;
    if ((uintptr_t)context & 3) return STATUS_INVALID_PARAMETER;
    uintptr_t expect = (flags & RTL_RUN_ONCE_ASYNC) ? ONCE_ASYNC : ONCE_RUNNING;
    uintptr_t val = (flags & RTL_RUN_ONCE_INIT_FAILED) ? 0 : ((uintptr_t)context | ONCE_DONE);
    if (flags & RTL_RUN_ONCE_ASYNC) {
        if (flags & RTL_RUN_ONCE_INIT_FAILED) return STATUS_SUCCESS;   /* others may still finish */
        if (!cas(w, expect, val)) return STATUS_OBJECT_NAME_COLLISION;
    } else {
        if (!cas(w, expect, val)) return STATUS_UNSUCCESSFUL;
    }
    RtlWakeAddressAll(w);
    return STATUS_SUCCESS;
}

NTSTATUS RtlRunOnceExecuteOnce(PRTL_RUN_ONCE once, PRTL_RUN_ONCE_INIT_FN fn, PVOID param, PVOID *context)
{
    NTSTATUS st = RtlRunOnceBeginInitialize(once, 0, context);
    if (st != STATUS_PENDING) return st;
    PVOID ctx = NULL;
    if (!fn(once, param, &ctx)) {
        RtlRunOnceComplete(once, RTL_RUN_ONCE_INIT_FAILED, NULL);
        return STATUS_UNSUCCESSFUL;
    }
    st = RtlRunOnceComplete(once, 0, ctx);
    if (NT_SUCCESS(st) && context) *context = ctx;
    return st;
}

/* ---------------- interlocked singly linked lists ----------------
 * x64 SLIST_HEADER: qword 0 = depth (16 bits) | sequence (48 bits),
 * qword 1 = first entry (16-byte aligned, low 4 bits zero). */

static int cas16(volatile uint64_t *h, uint64_t o0, uint64_t o1, uint64_t n0, uint64_t n1)
{
    unsigned char ok;
    __asm__ volatile("lock cmpxchg16b %1; sete %0"
                     : "=q"(ok), "+m"(*(volatile __int128 *)h), "+a"(o0), "+d"(o1)
                     : "b"(n0), "c"(n1) : "memory", "cc");
    return ok;
}

void RtlInitializeSListHead(PSLIST_HEADER h)
{
    h->Alignment = 0;
    h->Region = 0;
}

PSLIST_ENTRY RtlFirstEntrySList(const SLIST_HEADER *h)
{
    return (PSLIST_ENTRY)(uintptr_t)(h->Region & ~(uint64_t)15);
}

USHORT RtlQueryDepthSList(PSLIST_HEADER h)
{
    return (USHORT)(h->Alignment & 0xFFFF);
}

static uint64_t next_seq(uint64_t a, int depth_delta)
{
    uint64_t depth = (a + (uint64_t)(int64_t)depth_delta) & 0xFFFF;
    uint64_t seq = ((a >> 16) + 1) & 0xFFFFFFFFFFFFull;
    return depth | (seq << 16);
}

PSLIST_ENTRY RtlInterlockedPushEntrySList(PSLIST_HEADER h, PSLIST_ENTRY e)
{
    volatile uint64_t *q = (volatile uint64_t *)h;
    for (;;) {
        uint64_t a = q[0], r = q[1];
        e->Next = (PSLIST_ENTRY)(uintptr_t)(r & ~(uint64_t)15);
        if (cas16(q, a, r, next_seq(a, 1), (uint64_t)(uintptr_t)e)) return e->Next;
    }
}

PSLIST_ENTRY RtlInterlockedPopEntrySList(PSLIST_HEADER h)
{
    volatile uint64_t *q = (volatile uint64_t *)h;
    for (;;) {
        uint64_t a = q[0], r = q[1];
        PSLIST_ENTRY first = (PSLIST_ENTRY)(uintptr_t)(r & ~(uint64_t)15);
        if (!first) return NULL;
        /* the sequence number makes a stale `Next` fail the exchange (ABA) */
        if (cas16(q, a, r, next_seq(a, -1), (uint64_t)(uintptr_t)first->Next)) return first;
    }
}

PSLIST_ENTRY RtlInterlockedFlushSList(PSLIST_HEADER h)
{
    volatile uint64_t *q = (volatile uint64_t *)h;
    for (;;) {
        uint64_t a = q[0], r = q[1];
        if (!(r & ~(uint64_t)15)) return NULL;
        if (cas16(q, a, r, next_seq(a, 0) & ~(uint64_t)0xFFFF, 0))
            return (PSLIST_ENTRY)(uintptr_t)(r & ~(uint64_t)15);
    }
}

PSLIST_ENTRY RtlInterlockedPushListSListEx(PSLIST_HEADER h, PSLIST_ENTRY first, PSLIST_ENTRY last, ULONG count)
{
    volatile uint64_t *q = (volatile uint64_t *)h;
    for (;;) {
        uint64_t a = q[0], r = q[1];
        last->Next = (PSLIST_ENTRY)(uintptr_t)(r & ~(uint64_t)15);
        if (cas16(q, a, r, next_seq(a, (int)count), (uint64_t)(uintptr_t)first)) return last->Next;
    }
}
