/* nt_basic.c - phase 2 exit test: NT services through ntdll and the gate.
 *
 * Uses only documented-behaviour NT calls, so the same binary is meant to
 * run on real Windows too (reference output). No CRT; entry is `start`.
 * Exit code = number of failed checks.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "wbntapi.h"

/* freestanding: the compiler may still emit these */
void *memset(void *d, int c, size_t n) { unsigned char *p = d; while (n--) *p++ = (unsigned char)c; return d; }
void *memcpy(void *d, const void *s, size_t n) { unsigned char *p = d; const unsigned char *q = s; while (n--) *p++ = *q++; return d; }

static HANDLE out_handle;
static int failures;

static size_t slen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }

static void out(const char *s)
{
    IO_STATUS_BLOCK iosb;
    NtWriteFile(out_handle, NULL, NULL, NULL, &iosb, (PVOID)s, (ULONG)slen(s), NULL, NULL);
}

static void out_hex(uint64_t v)
{
    char buf[19] = "0x";
    int i = 17;
    buf[18] = 0;
    for (; i >= 2; i--) { buf[i] = "0123456789abcdef"[v & 15]; v >>= 4; }
    out(buf);
}

static void check(int ok, const char *what, uint64_t got)
{
    out(ok ? "PASS  " : "FAIL  ");
    out(what);
    if (!ok) { out("  (got "); out_hex(got); out(")"); failures++; }
    out("\n");
}

static uint8_t *teb(void)
{
    uint8_t *t;
    __asm__ volatile("mov %%gs:0x30, %0" : "=r"(t));
    return t;
}

static LARGE_INTEGER rel_ms(int64_t ms) { LARGE_INTEGER t; t.QuadPart = -ms * 10000; return t; }

/* ------------------------------------------------------------------ */

static volatile int thread_ran;
static volatile uint8_t *thread_teb;
static HANDLE ev_from_thread;

static NTSTATUS thread_simple(PVOID arg)
{
    thread_teb = teb();
    thread_ran = (int)(uintptr_t)arg;
    NtSetEvent(ev_from_thread, NULL);
    NtTerminateThread(NtCurrentThread(), 77);
    return 0; /* not reached */
}

static HANDLE counter_lock;
static volatile int counter;

static NTSTATUS thread_counter(PVOID arg)
{
    (void)arg;
    for (int i = 0; i < 1000; i++) {
        NtWaitForSingleObject(counter_lock, 0, NULL);
        int v = counter;
        if ((i & 63) == 0) NtYieldExecution();   /* widen the race window */
        counter = v + 1;
        NtReleaseMutant(counter_lock, NULL);
    }
    NtTerminateThread(NtCurrentThread(), 0);
    return 0;
}

static NTSTATUS thread_flag(PVOID arg)
{
    *(volatile int *)arg = 1;
    NtTerminateThread(NtCurrentThread(), 0);
    return 0;
}

static HANDLE new_thread(NTSTATUS (*fn)(PVOID), PVOID arg, ULONG flags)
{
    HANDLE h = NULL;
    NTSTATUS st = NtCreateThreadEx(&h, 0x1FFFFF, NULL, NtCurrentProcess(), (PVOID)fn, arg, flags, 0, 0, 0, NULL);
    return NT_SUCCESS(st) ? h : NULL;
}

/* ------------------------------------------------------------------ */

static void test_threads_and_events(void)
{
    NTSTATUS st = NtCreateEvent(&ev_from_thread, 0x1F0003, NULL, NotificationEvent, 0);
    check(st == STATUS_SUCCESS, "NtCreateEvent", (uint32_t)st);

    HANDLE th = new_thread(thread_simple, (PVOID)42, 0);
    check(th != NULL, "NtCreateThreadEx (11 args, 7 on the stack)", 0);

    LARGE_INTEGER t = rel_ms(5000);
    st = NtWaitForSingleObject(ev_from_thread, 0, &t);
    check(st == STATUS_WAIT_0 && thread_ran == 42, "thread ran and signaled event", (uint32_t)st);
    check(thread_teb && thread_teb != teb(), "thread has its own TEB in GS", (uint64_t)(uintptr_t)thread_teb);
    check(*(uint64_t *)(teb() + 0x48) != *(uint64_t *)(thread_teb + 0x48), "TEB ClientId.UniqueThread differs", 0);

    st = NtWaitForSingleObject(th, 0, &t);
    check(st == STATUS_WAIT_0, "wait on thread handle (thread exited)", (uint32_t)st);
    NtClose(th);
}

static void test_timeouts_and_multiple(void)
{
    HANDLE e1, e2;
    NtCreateEvent(&e1, 0x1F0003, NULL, SynchronizationEvent, 0);
    NtCreateEvent(&e2, 0x1F0003, NULL, SynchronizationEvent, 0);

    LARGE_INTEGER c0, c1, freq;
    NtQueryPerformanceCounter(&c0, &freq);
    LARGE_INTEGER t = rel_ms(30);
    NTSTATUS st = NtWaitForSingleObject(e1, 0, &t);
    NtQueryPerformanceCounter(&c1, NULL);
    int64_t ms = (c1.QuadPart - c0.QuadPart) * 1000 / freq.QuadPart;
    check(st == STATUS_TIMEOUT, "unsignaled wait times out", (uint32_t)st);
    check(ms >= 25 && ms < 1000, "timeout lasted ~30ms (QPC)", (uint64_t)ms);

    NtSetEvent(e2, NULL);
    HANDLE hs[2] = { e1, e2 };
    st = NtWaitForMultipleObjects(2, hs, WaitAny, 0, &t);
    check(st == STATUS_WAIT_0 + 1, "WaitAny returns index of signaled object", (uint32_t)st);

    LARGE_INTEGER zero; zero.QuadPart = 0;
    st = NtWaitForSingleObject(e2, 0, &zero);
    check(st == STATUS_TIMEOUT, "auto-reset event was consumed by the wait", (uint32_t)st);

    NtSetEvent(e1, NULL);
    NtSetEvent(e2, NULL);
    st = NtWaitForMultipleObjects(2, hs, WaitAll, 0, &t);
    check(st == STATUS_WAIT_0, "WaitAll with both signaled", (uint32_t)st);

    NtClose(e1);
    NtClose(e2);
}

static void test_mutant_semaphore(void)
{
    HANDLE m;
    LONG prev = 99;
    NtCreateMutant(&m, 0x1F0001, NULL, 1);
    NTSTATUS st = NtReleaseMutant(m, &prev);
    check(st == STATUS_SUCCESS && prev == 0, "release owned mutant (prev state 0)", (uint32_t)st);
    st = NtReleaseMutant(m, NULL);
    check(st == STATUS_MUTANT_NOT_OWNED, "release unowned mutant fails", (uint32_t)st);
    NtClose(m);

    HANDLE s;
    NtCreateSemaphore(&s, 0x1F0003, NULL, 0, 2);
    st = NtReleaseSemaphore(s, 2, &prev);
    check(st == STATUS_SUCCESS && prev == 0, "semaphore release 2", (uint32_t)st);
    st = NtReleaseSemaphore(s, 1, NULL);
    check(st == STATUS_SEMAPHORE_LIMIT_EXCEEDED, "semaphore over max fails", (uint32_t)st);
    LARGE_INTEGER zero; zero.QuadPart = 0;
    NTSTATUS a = NtWaitForSingleObject(s, 0, &zero);
    NTSTATUS b = NtWaitForSingleObject(s, 0, &zero);
    NTSTATUS c = NtWaitForSingleObject(s, 0, &zero);
    check(a == 0 && b == 0 && c == STATUS_TIMEOUT, "semaphore counts down to zero", (uint32_t)c);
    NtClose(s);

    /* 8 threads x 1000 increments under a mutant */
    NtCreateMutant(&counter_lock, 0x1F0001, NULL, 0);
    HANDLE th[8];
    for (int i = 0; i < 8; i++) th[i] = new_thread(thread_counter, NULL, 0);
    LARGE_INTEGER t = rel_ms(20000);
    st = NtWaitForMultipleObjects(8, th, WaitAll, 0, &t);
    check(st == STATUS_WAIT_0 && counter == 8000, "8 threads x 1000 under mutant = 8000", (uint64_t)counter);
    for (int i = 0; i < 8; i++) NtClose(th[i]);
    NtClose(counter_lock);
}

static void test_suspended(void)
{
    volatile int flag = 0;
    HANDLE th = new_thread(thread_flag, (PVOID)&flag, THREAD_CREATE_FLAGS_CREATE_SUSPENDED);
    LARGE_INTEGER t = rel_ms(30);
    NtDelayExecution(0, &t);
    check(th && flag == 0, "suspended thread does not run", (uint64_t)flag);
    ULONG prev = 0;
    NtResumeThread(th, &prev);
    t = rel_ms(5000);
    NTSTATUS st = NtWaitForSingleObject(th, 0, &t);
    check(prev == 1 && st == STATUS_WAIT_0 && flag == 1, "resumed thread runs", (uint32_t)st);
    NtClose(th);
}

static void test_memory(void)
{
    PVOID base = NULL;
    SIZE_T size = 1 << 20;
    NTSTATUS st = NtAllocateVirtualMemory(NtCurrentProcess(), &base, 0, &size, MEM_RESERVE, PAGE_NOACCESS);
    check(st == STATUS_SUCCESS && ((uintptr_t)base & 0xFFFF) == 0, "reserve 1 MiB, 64K aligned", (uintptr_t)base);

    MEMORY_BASIC_INFORMATION mbi;
    SIZE_T ret = 0;
    st = NtQueryVirtualMemory(NtCurrentProcess(), base, MemoryBasicInformation, &mbi, sizeof mbi, &ret);
    check(st == 0 && mbi.State == MEM_RESERVE && mbi.AllocationBase == base && ret == sizeof mbi,
          "query reserved region", mbi.State);

    PVOID p = (uint8_t *)base + 0x10000;
    SIZE_T len = 0x1800; /* rounds up to 2 pages */
    st = NtAllocateVirtualMemory(NtCurrentProcess(), &p, 0, &len, MEM_COMMIT, PAGE_READWRITE);
    check(st == 0 && p == (uint8_t *)base + 0x10000 && len == 0x2000, "commit 2 pages", len);
    ((volatile uint8_t *)p)[0x1FFF] = 0xAB;

    st = NtQueryVirtualMemory(NtCurrentProcess(), p, MemoryBasicInformation, &mbi, sizeof mbi, NULL);
    check(st == 0 && mbi.State == MEM_COMMIT && mbi.Protect == PAGE_READWRITE && mbi.RegionSize == 0x2000 &&
          mbi.Type == MEM_PRIVATE, "query committed pages", mbi.RegionSize);

    ULONG old = 0;
    PVOID pp = p;
    SIZE_T pl = 0x1000;
    st = NtProtectVirtualMemory(NtCurrentProcess(), &pp, &pl, PAGE_READONLY, &old);
    check(st == 0 && old == PAGE_READWRITE, "protect -> READONLY returns old READWRITE", old);

    pp = (uint8_t *)base;
    pl = 0x1000;
    st = NtProtectVirtualMemory(NtCurrentProcess(), &pp, &pl, PAGE_READWRITE, &old);
    check(st == STATUS_NOT_COMMITTED, "protect on reserved page fails", (uint32_t)st);

    pp = p; pl = 0x2000;
    st = NtFreeVirtualMemory(NtCurrentProcess(), &pp, &pl, MEM_DECOMMIT);
    check(st == 0, "decommit", (uint32_t)st);
    len = 0x1000; pp = p;
    NtAllocateVirtualMemory(NtCurrentProcess(), &pp, 0, &len, MEM_COMMIT, PAGE_READWRITE);
    pp = (uint8_t *)p + 0x1000; len = 0x1000;
    NtAllocateVirtualMemory(NtCurrentProcess(), &pp, 0, &len, MEM_COMMIT, PAGE_READWRITE);
    check(((volatile uint8_t *)p)[0x1FFF] == 0, "recommitted page is zeroed", ((volatile uint8_t *)p)[0x1FFF]);

    pp = base; pl = 0;
    st = NtFreeVirtualMemory(NtCurrentProcess(), &pp, &pl, MEM_RELEASE);
    check(st == 0 && pl == (1 << 20), "release whole region", pl);
    st = NtQueryVirtualMemory(NtCurrentProcess(), base, MemoryBasicInformation, &mbi, sizeof mbi, NULL);
    check(st == 0 && mbi.State == MEM_FREE, "released region is free", mbi.State);

    /* the exe itself is an image region */
    st = NtQueryVirtualMemory(NtCurrentProcess(), (PVOID)&failures, MemoryBasicInformation, &mbi, sizeof mbi, NULL);
    check(st == 0 && mbi.Type == MEM_IMAGE && mbi.State == MEM_COMMIT, "exe .data is MEM_IMAGE", mbi.Type);
}

/* The gate's core contract: registers nonvolatile in the Microsoft ABI but
 * volatile in System V (rdi, rsi, xmm6-15) survive a service call. */
static void test_gate_preserves_registers(void)
{
    uint64_t o_rdi, o_rsi, o_x6, o_x15;
    void *fn = (void *)NtYieldExecution;
    __asm__ volatile(
        "mov %%rsp, %%rbx\n\t"
        "and $-16, %%rsp\n\t"
        "sub $32, %%rsp\n\t"                    /* shadow space */
        "movabs $0x1111222233334444, %%rdi\n\t"
        "movabs $0x5555666677778888, %%rsi\n\t"
        "movq %%rdi, %%xmm6\n\t"
        "movq %%rsi, %%xmm15\n\t"
        "call *%%rax\n\t"
        "mov %%rbx, %%rsp\n\t"
        "movq %%xmm6, %%rcx\n\t"
        "movq %%xmm15, %%rdx\n\t"
        : "=D"(o_rdi), "=S"(o_rsi), "=c"(o_x6), "=d"(o_x15), "+a"(fn)
        :
        : "rbx", "r8", "r9", "r10", "r11", "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5",
          "xmm6", "xmm15", "memory", "cc");
    check(o_rdi == 0x1111222233334444ULL && o_rsi == 0x5555666677778888ULL,
          "gate preserves rdi/rsi", o_rdi);
    check(o_x6 == 0x1111222233334444ULL && o_x15 == 0x5555666677778888ULL,
          "gate preserves xmm6/xmm15", o_x6);
}

static void test_errors(void)
{
    NTSTATUS st = NtClose((HANDLE)(uintptr_t)0x12340);
    check(st == STATUS_INVALID_HANDLE, "NtClose(bogus) = STATUS_INVALID_HANDLE", (uint32_t)st);
}

int start(void)
{
    uint8_t *peb = *(uint8_t **)(teb() + 0x60);
    uint8_t *params = *(uint8_t **)(peb + PEB_PROCESS_PARAMETERS);
    out_handle = *(HANDLE *)(params + PARAMS_STANDARD_OUTPUT);

    out("nt_basic: NT services through ntdll.dll\n");
    test_threads_and_events();
    test_timeouts_and_multiple();
    test_mutant_semaphore();
    test_suspended();
    test_memory();
    test_gate_preserves_registers();
    test_errors();
    out(failures ? "nt_basic: FAILED\n" : "nt_basic: all checks passed\n");

    NtTerminateProcess(NtCurrentProcess(), failures);
    return failures;
}
