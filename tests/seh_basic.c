/* seh_basic.c - phase 4: Windows exceptions on top of Linux signals.
 *
 * Hardware faults (access violation, int3, divide by zero, ud2, guard
 * page) through vectored handlers; RaiseException; MSVC-style
 * __try/__except/__finally (seh_asm.S) through __C_specific_handler and
 * RtlUnwindEx, including unwinding through several C frames and register
 * restoration; exceptions on a second thread; and finally an unhandled
 * exception reaching the top-level filter. Output must match
 * tests/expected/seh_basic.out.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "testlib.h"

TESTLIB_CRT

int  seh_try_av(void);
int  seh_try_call(void (*fn)(void));
void seh_finally_call(void (*fn)(void));

static void t_out_hex(unsigned long long v)
{
    char b[19] = "0x";
    int i = 2, started = 0;
    for (int s = 60; s >= 0; s -= 4) {
        int d = (int)((v >> s) & 15);
        if (d || started || s == 0) { b[i++] = "0123456789abcdef"[d]; started = 1; }
    }
    b[i] = 0;
    t_out(b);
}

/* ---------------- vectored handler that fixes up and continues ---------------- */

static volatile DWORD expect_code;      /* 0 = not armed */
static volatile int   skip_bytes;
static volatile DWORD seen_code, seen_params;
static volatile ULONG_PTR seen_info0, seen_info1;
static volatile int   seen_rip_matches;

static LONG WINAPI fixup_handler(EXCEPTION_POINTERS *p)
{
    if (!expect_code || p->ExceptionRecord->ExceptionCode != expect_code) return EXCEPTION_CONTINUE_SEARCH;
    seen_code = p->ExceptionRecord->ExceptionCode;
    seen_params = p->ExceptionRecord->NumberParameters;
    seen_info0 = p->ExceptionRecord->ExceptionInformation[0];
    seen_info1 = p->ExceptionRecord->ExceptionInformation[1];
    seen_rip_matches = (ULONG_PTR)p->ExceptionRecord->ExceptionAddress == p->ContextRecord->Rip;
    p->ContextRecord->Rip += skip_bytes;
    expect_code = 0;
    return EXCEPTION_CONTINUE_EXECUTION;
}

static void arm(DWORD code, int skip) { seen_code = 0; skip_bytes = skip; expect_code = code; }

/* ---------------- frame-based helpers (used from seh_asm.S) ---------------- */

static volatile DWORD filter_expect;
static volatile DWORD filter_seen;
static volatile int finally_ran;

LONG test_filter(EXCEPTION_POINTERS *p, PVOID frame)
{
    (void)frame;
    filter_seen = p->ExceptionRecord->ExceptionCode;
    return p->ExceptionRecord->ExceptionCode == filter_expect ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH;
}

void term_handler(BOOLEAN abnormal, PVOID frame)
{
    (void)frame;
    finally_ran = abnormal ? 1 : 2;
}

static volatile ULONG_PTR bad_address = 0x30;

static __attribute__((noinline)) int deep(int n)
{
    if (n == 0) return *(volatile int *)bad_address;   /* read fault three frames down */
    return deep(n - 1) + 1;
}
static void deep_fault(void)   { deep(3); }
static void raise_custom(void) { RaiseException(0xE0000001, 0, 0, NULL); }
static void finally_then_fault(void) { seh_finally_call(deep_fault); }

/* ---------------- tests ---------------- */

static void test_hardware(void)
{
    PVOID cookie = AddVectoredExceptionHandler(1, fixup_handler);
    t_check(cookie != NULL, "AddVectoredExceptionHandler", 0);

    arm(0xC0000005, 6);                                  /* movl $1,(%rax) is 6 bytes */
    __asm__ volatile("mov $0x10, %%rax\n\tmovl $1, (%%rax)" ::: "rax", "memory");
    t_check(seen_code == 0xC0000005 && seen_params == 2 && seen_info0 == 1 && seen_info1 == 0x10 && seen_rip_matches,
            "write to 0x10 -> ACCESS_VIOLATION (write, address 0x10), resumed", seen_code);

    arm(0x80000003, 1);
    __asm__ volatile("int3");
    t_check(seen_code == 0x80000003 && seen_rip_matches, "int3 -> BREAKPOINT at the int3 instruction", seen_code);

    arm(0xC0000094, 2);
    __asm__ volatile("xor %%edx, %%edx\n\txor %%ecx, %%ecx\n\tmov $1, %%eax\n\tdiv %%ecx" ::: "rax", "rcx", "rdx");
    t_check(seen_code == 0xC0000094, "div by zero -> INTEGER_DIVIDE_BY_ZERO", seen_code);

    arm(0xC000001D, 2);
    __asm__ volatile("ud2");
    t_check(seen_code == 0xC000001D, "ud2 -> ILLEGAL_INSTRUCTION", seen_code);

    ULONG_PTR args[2] = { 0xAAAA, 0xBBBB };
    arm(0xE0001234, 0);
    RaiseException(0xE0001234, 0, 2, args);
    t_check(seen_code == 0xE0001234 && seen_params == 2 && seen_info0 == 0xAAAA && seen_info1 == 0xBBBB,
            "RaiseException with parameters, handler continues execution", seen_code);

    volatile unsigned char *g = VirtualAlloc(NULL, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE | PAGE_GUARD);
    arm(0x80000001, 0);                                  /* retry the access after the guard is lifted */
    unsigned char v = g[100];
    MEMORY_BASIC_INFORMATION mbi;
    VirtualQuery((void *)g, &mbi, sizeof mbi);
    t_check(seen_code == 0x80000001 && v == 0 && mbi.Protect == PAGE_READWRITE,
            "PAGE_GUARD: one GUARD_PAGE_VIOLATION, then normal access", seen_code);
    VirtualFree((void *)g, 0, MEM_RELEASE);

    t_check(RemoveVectoredExceptionHandler(cookie) == 1, "RemoveVectoredExceptionHandler", 0);
}

static void test_frames(void)
{
    t_check(seh_try_av() == 1, "__try/__except(1) catches an access violation", 0);

    filter_expect = 0xC0000005;
    int r = seh_try_call(deep_fault);
    t_check(r == (int)0xC0000005, "fault 4 frames deep unwinds to __except, rbx restored", (unsigned)r);

    filter_expect = 0xE0000001;
    r = seh_try_call(raise_custom);
    t_check(r == (int)0xE0000001 && filter_seen == 0xE0000001, "filter selects RaiseException code", (unsigned)r);

    filter_expect = 0xC0000005;
    finally_ran = 0;
    r = seh_try_call(finally_then_fault);
    t_check(r == (int)0xC0000005 && finally_ran == 1, "__finally runs (abnormally) during the unwind", (unsigned)finally_ran);
}

static DWORD WINAPI thread_seh(LPVOID arg)
{
    (void)arg;
    return seh_try_av() == 1 ? 7 : 0;
}

static void test_thread(void)
{
    HANDLE th = CreateThread(NULL, 0, thread_seh, NULL, 0, NULL);
    DWORD code = 0;
    WaitForSingleObject(th, 5000);
    GetExitCodeThread(th, &code);
    CloseHandle(th);
    t_check(code == 7, "exceptions on a second thread use that thread's stack", code);
}

static LONG WINAPI top_level_filter(EXCEPTION_POINTERS *p)
{
    t_out("top-level filter: unhandled exception ");
    t_out_hex(p->ExceptionRecord->ExceptionCode);
    t_out(t_failures ? "\nseh_basic: FAILED\n" : "\nseh_basic: all checks passed\n");
    ExitProcess((UINT)t_failures);
}

int start(void)
{
    t_out("seh_basic: exceptions\n");
    test_hardware();
    test_frames();
    test_thread();

    SetUnhandledExceptionFilter(top_level_filter);
    bad_address = 0x40;
    (void)*(volatile int *)bad_address;                  /* nobody handles this one */
    t_out("FAIL  unhandled exception did not reach the filter\n");
    ExitProcess(1);
}
