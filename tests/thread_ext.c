/* thread_ext.c - phase 9a kernel32: user APCs and alertable waits, waitable
 * timers (signal, auto reset, periodic with completion routine, cancel),
 * SuspendThread/GetThreadContext/OpenThread, affinity, fibers, Toolhelp
 * snapshots, processor and memory information, psapi, MulDiv,
 * FindNLSStringEx, GetFinalPathNameByHandleW and ReplaceFileW.
 * Output must match tests/expected/thread_ext.out; nothing that depends on
 * the machine is printed.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#pragma GCC diagnostic ignored "-Warray-bounds"   /* GetCurrentFiber reads gs:[0x20] */
#include <windows.h>
#include <tlhelp32.h>
#include <psapi.h>
#include "testlib.h"

TESTLIB_CRT

static int w_eq(const WCHAR *a, const WCHAR *b)
{
    while (*a && *a == *b) a++, b++;
    return *a == *b;
}

static WCHAR w_up(WCHAR c) { return c >= 'a' && c <= 'z' ? (WCHAR)(c - 32) : c; }

static int w_ends_with_i(const WCHAR *s, const WCHAR *suffix)
{
    int n = 0, m = 0;
    while (s[n]) n++;
    while (suffix[m]) m++;
    if (m > n) return 0;
    for (int i = 0; i < m; i++) if (w_up(s[n - m + i]) != w_up(suffix[i])) return 0;
    return 1;
}

/* ---------------- APCs ---------------- */

static volatile LONG apc_sum, apc_calls;

static void CALLBACK apc_fn(ULONG_PTR data)
{
    apc_sum += (LONG)data;
    apc_calls++;
}

static void test_apc(void)
{
    t_check(QueueUserAPC(apc_fn, GetCurrentThread(), 5) != 0, "QueueUserAPC", 0);
    t_check(QueueUserAPC(apc_fn, GetCurrentThread(), 7) != 0, "QueueUserAPC second", 0);
    SleepEx(0, FALSE);
    t_check(apc_calls == 0, "non-alertable sleep runs no APC", apc_calls);
    DWORD r = SleepEx(0, TRUE);
    t_check(r == WAIT_IO_COMPLETION, "SleepEx alertable = WAIT_IO_COMPLETION", r);
    t_check(apc_calls == 2 && apc_sum == 12, "both APCs ran, in one wait", apc_calls * 100 + apc_sum);

    HANDLE ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    QueueUserAPC(apc_fn, GetCurrentThread(), 1);
    r = WaitForSingleObjectEx(ev, 0, FALSE);
    t_check(r == WAIT_TIMEOUT && apc_calls == 2, "non-alertable wait keeps the APC", r);
    r = WaitForSingleObjectEx(ev, 1000, TRUE);
    t_check(r == WAIT_IO_COMPLETION && apc_calls == 3, "alertable wait on unsignaled event runs it", r);

    SetEvent(ev);
    QueueUserAPC(apc_fn, GetCurrentThread(), 1);
    r = WaitForSingleObjectEx(ev, 0, TRUE);
    t_out("signaled event + pending APC: ");
    t_out(r == WAIT_OBJECT_0 ? "object" : r == WAIT_IO_COMPLETION ? "apc" : "other");
    t_out("\n");
    SleepEx(0, TRUE);
    t_check(apc_calls == 4, "APC delivered at last", apc_calls);

    HANDLE hs[1] = { ev };
    ResetEvent(ev);
    QueueUserAPC(apc_fn, GetCurrentThread(), 1);
    r = WaitForMultipleObjectsEx(1, hs, FALSE, 1000, TRUE);
    t_check(r == WAIT_IO_COMPLETION && apc_calls == 5, "WaitForMultipleObjectsEx alertable", r);
    CloseHandle(ev);
}

/* APC to another thread, which sleeps alertably */
static volatile LONG other_ran;
static void CALLBACK other_apc(ULONG_PTR data) { other_ran = (LONG)data; }

static DWORD WINAPI alertable_sleeper(LPVOID arg)
{
    (void)arg;
    DWORD r = SleepEx(5000, TRUE);
    return r;
}

static void test_apc_other_thread(void)
{
    HANDLE t = CreateThread(NULL, 0, alertable_sleeper, NULL, 0, NULL);
    Sleep(50);
    t_check(QueueUserAPC(other_apc, t, 42) != 0, "QueueUserAPC to another thread", 0);
    DWORD r = WaitForSingleObject(t, 3000);
    DWORD code = 0;
    GetExitCodeThread(t, &code);
    t_check(r == WAIT_OBJECT_0 && code == WAIT_IO_COMPLETION && other_ran == 42,
            "sleeping thread woke for its APC", code);
    CloseHandle(t);
}

/* ---------------- waitable timers ---------------- */

static volatile LONG timer_calls;
static void *timer_ctx_seen;

static void CALLBACK timer_routine(LPVOID ctx, DWORD low, DWORD high)
{
    (void)low; (void)high;
    timer_ctx_seen = ctx;
    timer_calls++;
}

static void test_timers(void)
{
    HANDLE m = CreateWaitableTimerW(NULL, TRUE, NULL);
    t_check(m != NULL, "CreateWaitableTimerW manual", 0);
    t_check(WaitForSingleObject(m, 0) == WAIT_TIMEOUT, "new timer is unsignaled", 0);
    LARGE_INTEGER due;
    due.QuadPart = -200000;                                   /* 20 ms */
    t_check(SetWaitableTimer(m, &due, 0, NULL, NULL, FALSE), "SetWaitableTimer relative", GetLastError());
    t_check(WaitForSingleObject(m, 0) == WAIT_TIMEOUT, "not yet due", 0);
    t_check(WaitForSingleObject(m, 2000) == WAIT_OBJECT_0, "manual timer fires", 0);
    t_check(WaitForSingleObject(m, 0) == WAIT_OBJECT_0, "manual timer stays signaled", 0);
    due.QuadPart = -10000000;                                 /* 1 s, then cancelled */
    SetWaitableTimer(m, &due, 0, NULL, NULL, FALSE);
    t_check(WaitForSingleObject(m, 0) == WAIT_TIMEOUT, "setting again resets the state", 0);
    t_check(CancelWaitableTimer(m), "CancelWaitableTimer", GetLastError());
    t_check(WaitForSingleObject(m, 100) == WAIT_TIMEOUT, "cancelled timer never fires", 0);
    CloseHandle(m);

    HANDLE a = CreateWaitableTimerExW(NULL, NULL, 0, TIMER_ALL_ACCESS);
    t_check(a != NULL, "CreateWaitableTimerExW auto reset", 0);
    due.QuadPart = -100000;
    SetWaitableTimer(a, &due, 0, NULL, NULL, FALSE);
    t_check(WaitForSingleObject(a, 2000) == WAIT_OBJECT_0, "auto timer fires", 0);
    t_check(WaitForSingleObject(a, 0) == WAIT_TIMEOUT, "auto timer reset by the wait", 0);

    /* periodic, with a completion routine run as an APC */
    due.QuadPart = -100000;
    t_check(SetWaitableTimer(a, &due, 10, timer_routine, (LPVOID)0x1234, FALSE), "periodic timer with routine", 0);
    for (int i = 0; i < 200 && timer_calls < 3; i++) SleepEx(100, TRUE);
    t_check(timer_calls >= 3 && timer_ctx_seen == (void *)0x1234, "routine runs each period with its context",
            timer_calls);
    CancelWaitableTimer(a);
    SleepEx(0, TRUE);
    LONG calls = timer_calls;
    SleepEx(60, TRUE);
    t_check(timer_calls == calls, "no routine after cancel", timer_calls - calls);

    /* absolute due time in the past fires at once */
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    due.LowPart = ft.dwLowDateTime;
    due.HighPart = (LONG)ft.dwHighDateTime;
    due.QuadPart -= 10000000;
    SetWaitableTimer(a, &due, 0, NULL, NULL, FALSE);
    t_check(WaitForSingleObject(a, 1000) == WAIT_OBJECT_0, "absolute due time in the past", 0);
    CloseHandle(a);

    HANDLE ansi = CreateWaitableTimerA(NULL, FALSE, NULL);
    t_check(ansi != NULL, "CreateWaitableTimerA", 0);
    CloseHandle(ansi);
}

/* ---------------- suspend / context ---------------- */

static volatile LONG spin_count, spin_stop;

static DWORD WINAPI spinner(LPVOID arg)
{
    (void)arg;
    while (!spin_stop) spin_count++;
    return 7;
}

static DWORD WINAPI waiter(LPVOID arg)
{
    WaitForSingleObject((HANDLE)arg, INFINITE);
    return 9;
}

static void test_suspend(void)
{
    DWORD tid;
    HANDLE t = CreateThread(NULL, 0, spinner, NULL, 0, &tid);
    while (spin_count < 1000) Sleep(1);
    DWORD r = SuspendThread(t);
    t_check(r == 0, "SuspendThread first = 0", r);
    r = SuspendThread(t);
    t_check(r == 1, "SuspendThread second = 1", r);
    LONG c1 = spin_count;
    Sleep(30);
    LONG c2 = spin_count;
    t_check(c1 == c2, "suspended thread does not run", (unsigned long long)(c2 - c1));

    CONTEXT ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.ContextFlags = CONTEXT_FULL;
    t_check(GetThreadContext(t, &ctx), "GetThreadContext of suspended thread", GetLastError());
    t_check(ctx.Rip != 0 && ctx.Rsp != 0, "context has rip and rsp", 0);
    t_check((ctx.ContextFlags & CONTEXT_FULL) == CONTEXT_FULL, "ContextFlags kept", ctx.ContextFlags);

    HANDLE o = OpenThread(THREAD_ALL_ACCESS, FALSE, tid);
    t_check(o != NULL, "OpenThread by id", GetLastError());
    t_check(GetThreadId(o) == tid, "opened handle names the same thread", 0);
    r = SuspendThread(o);
    t_check(r == 2, "suspend count shared through both handles", r);
    t_check(ResumeThread(o) == 3, "ResumeThread = 3", 0);
    CloseHandle(o);
    t_check(ResumeThread(t) == 2, "ResumeThread = 2", 0);
    t_check(ResumeThread(t) == 1, "ResumeThread = 1", 0);
    t_check(ResumeThread(t) == 0, "ResumeThread on running thread = 0", 0);
    c1 = spin_count;
    Sleep(30);
    t_check(spin_count != c1, "resumed thread runs again", 0);
    spin_stop = 1;
    WaitForSingleObject(t, INFINITE);
    DWORD code;
    GetExitCodeThread(t, &code);
    t_check(code == 7, "spinner exit code", code);
    CloseHandle(t);

    /* a thread blocked in a wait */
    HANDLE ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    t = CreateThread(NULL, 0, waiter, ev, 0, NULL);
    Sleep(30);
    t_check(SuspendThread(t) == 0, "suspend a waiting thread", 0);
    memset(&ctx, 0, sizeof ctx);
    ctx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    t_check(GetThreadContext(t, &ctx) && ctx.Rip != 0, "context of a waiting thread", 0);
    SetEvent(ev);
    Sleep(30);
    t_check(WaitForSingleObject(t, 0) == WAIT_TIMEOUT, "suspended waiter does not return", 0);
    ResumeThread(t);
    t_check(WaitForSingleObject(t, 2000) == WAIT_OBJECT_0, "resumed waiter finishes", 0);
    CloseHandle(t);
    CloseHandle(ev);

    /* created suspended: resume count */
    t = CreateThread(NULL, 0, waiter, GetCurrentProcess(), CREATE_SUSPENDED, NULL);
    t_check(SuspendThread(t) == 1, "CREATE_SUSPENDED count = 1", 0);
    t_check(ResumeThread(t) == 2, "resume back to 1", 0);
    TerminateThread(t, 0);
    CloseHandle(t);

    SetLastError(0);
    t_check(OpenThread(THREAD_ALL_ACCESS, FALSE, 0xFFFFFFF0) == NULL, "OpenThread bad id fails", 0);
    t_check(GetLastError() == ERROR_INVALID_PARAMETER, "  ERROR_INVALID_PARAMETER", GetLastError());

    DWORD_PTR old = SetThreadAffinityMask(GetCurrentThread(), 1);
    t_check(old != 0 && (old & 1), "SetThreadAffinityMask returns the old mask", old);
    t_check(SetThreadAffinityMask(GetCurrentThread(), old) == 1, "mask was applied", 0);

    ULONG_PTR lo = 0, hi = 0;
    GetCurrentThreadStackLimits(&lo, &hi);
    t_check(lo < (ULONG_PTR)&lo && (ULONG_PTR)&lo < hi, "GetCurrentThreadStackLimits brackets a local", 0);
    ULONG g = 0x4000;
    t_check(SetThreadStackGuarantee(&g) && g == 0, "SetThreadStackGuarantee returns 0 first", g);
    t_check(FlushInstructionCache(GetCurrentProcess(), (LPCVOID)test_suspend, 16), "FlushInstructionCache", 0);
}

/* ---------------- fibers ---------------- */

static LPVOID main_fiber;
static int fiber_steps[4], fiber_n;

static void WINAPI fiber_fn(LPVOID param)
{
    fiber_steps[fiber_n++] = (int)(INT_PTR)param;
    fiber_steps[fiber_n++] = (int)(INT_PTR)GetFiberData();
    SwitchToFiber(main_fiber);
    fiber_steps[fiber_n++] = 30;
    SwitchToFiber(main_fiber);
}

static void test_fibers(void)
{
    t_check(!IsThreadAFiber(), "thread is not a fiber yet", 0);
    main_fiber = ConvertThreadToFiber((LPVOID)0x77);
    t_check(main_fiber != NULL, "ConvertThreadToFiber", GetLastError());
    t_check(IsThreadAFiber() && GetCurrentFiber() == main_fiber, "now a fiber", 0);
    t_check(GetFiberData() == (LPVOID)0x77, "GetFiberData of the main fiber", 0);
    SetLastError(0);
    t_check(ConvertThreadToFiber(NULL) == NULL && GetLastError() == ERROR_ALREADY_FIBER,
            "converting twice fails", GetLastError());

    LPVOID f = CreateFiberEx(0, 64 * 1024, 0, fiber_fn, (LPVOID)11);
    t_check(f != NULL, "CreateFiberEx", GetLastError());
    volatile double keep = 1.5;
    SwitchToFiber(f);
    t_check(fiber_n == 2 && fiber_steps[0] == 11 && fiber_steps[1] == 11, "fiber ran with its parameter",
            fiber_steps[0]);
    t_check(GetCurrentFiber() == main_fiber, "back on the main fiber", 0);
    SwitchToFiber(f);
    t_check(fiber_n == 3 && fiber_steps[2] == 30, "fiber resumed where it stopped", fiber_n);
    t_check(keep == 1.5, "locals survive switches", 0);
    DeleteFiber(f);
    t_check(ConvertFiberToThread(), "ConvertFiberToThread", GetLastError());
    t_check(!IsThreadAFiber(), "no longer a fiber", 0);
}

/* ---------------- Toolhelp / psapi ---------------- */

static void test_toolhelp(void)
{
    HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS | TH32CS_SNAPTHREAD, 0);
    t_check(s != INVALID_HANDLE_VALUE, "CreateToolhelp32Snapshot", GetLastError());
    PROCESSENTRY32W pe;
    pe.dwSize = sizeof pe;
    int found = 0, entries = 0;
    for (BOOL ok = Process32FirstW(s, &pe); ok; ok = Process32NextW(s, &pe)) {
        entries++;
        if (pe.th32ProcessID == GetCurrentProcessId()) {
            found = 1;
            t_check(pe.cntThreads >= 1, "own process has threads", pe.cntThreads);
            t_check(w_ends_with_i(pe.szExeFile, L"thread_ext.exe"), "own exe name", 0);
        }
    }
    t_check(found, "own process listed", entries);
    t_check(GetLastError() == ERROR_NO_MORE_FILES, "process walk ends with ERROR_NO_MORE_FILES", GetLastError());

    THREADENTRY32 te;
    te.dwSize = sizeof te;
    found = 0;
    for (BOOL ok = Thread32First(s, &te); ok; ok = Thread32Next(s, &te))
        if (te.th32ThreadID == GetCurrentThreadId() && te.th32OwnerProcessID == GetCurrentProcessId()) found = 1;
    t_check(found, "own thread listed", 0);
    CloseHandle(s);

    s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32 pa;
    pa.dwSize = sizeof pa;
    found = 0;
    for (BOOL ok = Process32First(s, &pa); ok; ok = Process32Next(s, &pa))
        if (pa.th32ProcessID == GetCurrentProcessId()) found = 1;
    t_check(found, "ANSI process walk", 0);
    CloseHandle(s);

    PROCESS_MEMORY_COUNTERS pmc;
    t_check(K32GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof pmc) && pmc.WorkingSetSize > 0,
            "K32GetProcessMemoryInfo", GetLastError());
    WCHAR a[MAX_PATH], b[MAX_PATH];
    DWORD na = GetModuleFileNameW(NULL, a, MAX_PATH);
    DWORD nb = K32GetModuleFileNameExW(GetCurrentProcess(), NULL, b, MAX_PATH);
    t_check(na && na == nb && w_eq(a, b), "K32GetModuleFileNameExW = GetModuleFileNameW", nb);
    char img[MAX_PATH];
    DWORD ni = K32GetProcessImageFileNameA(GetCurrentProcess(), img, MAX_PATH);
    const char pre[] = "\\Device\\HarddiskVolume";
    int pre_ok = ni > sizeof pre;
    for (unsigned i = 0; pre_ok && i < sizeof pre - 1; i++) if (img[i] != pre[i]) pre_ok = 0;
    t_check(pre_ok, "K32GetProcessImageFileNameA is a device path", ni);
}

/* ---------------- system information ---------------- */

static void test_sysinfo(void)
{
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    DWORD len = 0;
    SetLastError(0);
    BOOL ok = GetLogicalProcessorInformation(NULL, &len);
    t_check(!ok && GetLastError() == ERROR_INSUFFICIENT_BUFFER, "GetLogicalProcessorInformation sizing",
            GetLastError());
    t_check(len && len % sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION) == 0, "size is whole entries", len);
    static SYSTEM_LOGICAL_PROCESSOR_INFORMATION info[256];
    len = sizeof info;
    t_check(GetLogicalProcessorInformation(info, &len), "GetLogicalProcessorInformation", GetLastError());
    DWORD n = len / sizeof info[0], logical = 0, cores = 0, packages = 0, caches = 0;
    for (DWORD i = 0; i < n; i++) {
        if (info[i].Relationship == RelationProcessorCore) {
            cores++;
            for (ULONG_PTR m = info[i].ProcessorMask; m; m &= m - 1) logical++;
        } else if (info[i].Relationship == RelationProcessorPackage) packages++;
        else if (info[i].Relationship == RelationCache) caches++;
    }
    t_check(cores >= 1 && packages >= 1, "cores and packages reported", cores);
    t_check(logical == si.dwNumberOfProcessors, "core masks cover every logical processor", logical);
    t_check(caches >= 1, "caches reported", caches);
    t_check(GetActiveProcessorCount(ALL_PROCESSOR_GROUPS) == si.dwNumberOfProcessors, "GetActiveProcessorCount", 0);

    MEMORYSTATUSEX ms;
    ms.dwLength = sizeof ms - 1;
    SetLastError(0);
    t_check(!GlobalMemoryStatusEx(&ms) && GetLastError() == ERROR_INVALID_PARAMETER,
            "GlobalMemoryStatusEx checks dwLength", GetLastError());
    ms.dwLength = sizeof ms;
    t_check(GlobalMemoryStatusEx(&ms), "GlobalMemoryStatusEx", GetLastError());
    t_check(ms.ullTotalPhys > ms.ullAvailPhys && ms.ullAvailPhys > 0 && ms.dwMemoryLoad <= 100, "physical memory", 0);
    t_check(ms.ullTotalPageFile >= ms.ullTotalPhys, "commit limit >= physical", 0);
    t_check(ms.ullTotalVirtual == 0x7FFFFFFE0000ULL, "128 TiB user address space", ms.ullTotalVirtual >> 20);
    t_check(ms.ullAvailVirtual > 0 && ms.ullAvailVirtual < ms.ullTotalVirtual, "available virtual", 0);
    ULONGLONG kb = 0;
    t_check(GetPhysicallyInstalledSystemMemory(&kb) && kb * 1024 >= ms.ullTotalPhys / 2,
            "GetPhysicallyInstalledSystemMemory", 0);
    SYSTEM_POWER_STATUS ps;
    t_check(GetSystemPowerStatus(&ps), "GetSystemPowerStatus", 0);
}

/* ---------------- misc ---------------- */

static void test_misc(void)
{
    t_check(MulDiv(10, 3, 2) == 15, "MulDiv 10*3/2", (unsigned)MulDiv(10, 3, 2));
    t_check(MulDiv(7, 1, 2) == 4, "MulDiv rounds 3.5 up", (unsigned)MulDiv(7, 1, 2));
    t_out("MulDiv(-7,1,2) = ");
    int v = MulDiv(-7, 1, 2);
    t_out(v < 0 ? "-" : "");
    t_out_u((unsigned)(v < 0 ? -v : v));
    t_out("\nMulDiv(7,-1,2) = ");
    v = MulDiv(7, -1, 2);
    t_out(v < 0 ? "-" : "");
    t_out_u((unsigned)(v < 0 ? -v : v));
    t_out("\n");
    t_check(MulDiv(1, 1, 0) == -1, "MulDiv by zero = -1", 0);
    t_check(MulDiv(0x7FFFFFFF, 2, 1) == -1, "MulDiv overflow = -1", 0);
    t_check(MulDiv(0x40000000, 4, 2) == (int)0x80000000 || MulDiv(0x40000000, 4, 2) == -1, "MulDiv at the edge", 0);
    t_out("MulDiv(0x40000000,4,2) = ");
    t_out(MulDiv(0x40000000, 4, 2) == -1 ? "-1" : "other");
    t_out("\n");

    int found = 0;
    int pos = FindNLSStringEx(LOCALE_NAME_USER_DEFAULT, FIND_FROMSTART, L"Hello World Hello", -1, L"hello", -1,
                              &found, NULL, NULL, 0);
    t_check(pos == -1, "FindNLSStringEx is case sensitive by default", (unsigned)pos);
    pos = FindNLSStringEx(LOCALE_NAME_USER_DEFAULT, FIND_FROMSTART | NORM_IGNORECASE, L"Hello World Hello", -1,
                          L"hello", -1, &found, NULL, NULL, 0);
    t_check(pos == 0 && found == 5, "FIND_FROMSTART ignore case", (unsigned)pos);
    pos = FindNLSStringEx(LOCALE_NAME_USER_DEFAULT, FIND_FROMEND, L"Hello World Hello", -1, L"Hello", -1,
                          &found, NULL, NULL, 0);
    t_check(pos == 12, "FIND_FROMEND", (unsigned)pos);
    pos = FindNLSStringEx(LOCALE_NAME_USER_DEFAULT, FIND_STARTSWITH, L"Hello World", -1, L"World", -1,
                          &found, NULL, NULL, 0);
    t_check(pos == -1, "FIND_STARTSWITH miss", (unsigned)pos);
    pos = FindNLSStringEx(LOCALE_NAME_USER_DEFAULT, FIND_ENDSWITH, L"Hello World", -1, L"World", -1,
                          &found, NULL, NULL, 0);
    t_check(pos == 6, "FIND_ENDSWITH", (unsigned)pos);
    SetLastError(0);
    pos = FindNLSStringEx(LOCALE_NAME_USER_DEFAULT, 0, L"abc", 0, L"a", -1, &found, NULL, NULL, 0);
    t_check(pos == -1, "empty source finds nothing", (unsigned)pos);
    t_out("FindNLSStringEx empty source error = ");
    t_out_u(GetLastError());
    t_out("\n");

    TIME_ZONE_INFORMATION tz;
    DYNAMIC_TIME_ZONE_INFORMATION dtz;
    DWORD r1 = GetTimeZoneInformation(&tz), r2 = GetDynamicTimeZoneInformation(&dtz);
    t_check(r1 == r2 && tz.Bias == dtz.Bias, "dynamic time zone matches", 0);

    ULARGE_INTEGER avail, total, freeb;
    t_check(GetDiskFreeSpaceExA(NULL, &avail, &total, &freeb) && total.QuadPart >= freeb.QuadPart,
            "GetDiskFreeSpaceExA", GetLastError());
}

static void write_file(const WCHAR *name, const char *data)
{
    HANDLE h = CreateFileW(name, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD w;
    WriteFile(h, data, (DWORD)t_strlen(data), &w, NULL);
    CloseHandle(h);
}

static int file_is(const WCHAR *name, const char *data)
{
    HANDLE h = CreateFileW(name, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    char buf[64];
    DWORD got = 0;
    ReadFile(h, buf, sizeof buf - 1, &got, NULL);
    CloseHandle(h);
    buf[got] = 0;
    for (DWORD i = 0; ; i++) {
        if (buf[i] != data[i]) return 0;
        if (!data[i]) return 1;
    }
}

static void test_files(void)
{
    const WCHAR *name = L"thread_ext_fpn.tmp";
    write_file(name, "x");
    HANDLE h = CreateFileW(name, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    WCHAR full[MAX_PATH], fin[MAX_PATH + 8], expect[MAX_PATH + 8];
    GetFullPathNameW(name, MAX_PATH, full, NULL);
    expect[0] = '\\'; expect[1] = '\\'; expect[2] = '?'; expect[3] = '\\';
    int k = 0;
    while (full[k]) { expect[4 + k] = full[k]; k++; }
    expect[4 + k] = 0;
    DWORD n = GetFinalPathNameByHandleW(h, fin, MAX_PATH + 8, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    t_check(n == (DWORD)(k + 4) && w_eq(fin, expect), "GetFinalPathNameByHandleW DOS", n);
    n = GetFinalPathNameByHandleW(h, fin, 3, VOLUME_NAME_DOS);
    t_check(n == (DWORD)(k + 5), "small buffer returns the size with terminator", n);
    n = GetFinalPathNameByHandleW(h, fin, MAX_PATH + 8, VOLUME_NAME_NONE);
    t_check(n == (DWORD)(k - 2) && w_eq(fin, full + 2), "VOLUME_NAME_NONE drops the drive", n);
    n = GetFinalPathNameByHandleW(h, fin, MAX_PATH + 8, VOLUME_NAME_NT);
    t_check(n > 22 && fin[0] == '\\' && fin[1] == 'D' && w_ends_with_i(fin, L"\\thread_ext_fpn.tmp"),
            "VOLUME_NAME_NT is a device path", n);
    CloseHandle(h);
    DeleteFileW(name);

    write_file(L"thread_ext_old.tmp", "old");
    write_file(L"thread_ext_new.tmp", "new");
    DeleteFileW(L"thread_ext_bak.tmp");
    t_check(ReplaceFileW(L"thread_ext_old.tmp", L"thread_ext_new.tmp", L"thread_ext_bak.tmp", 0, NULL, NULL),
            "ReplaceFileW", GetLastError());
    t_check(file_is(L"thread_ext_old.tmp", "new"), "replaced file has the new data", 0);
    t_check(file_is(L"thread_ext_bak.tmp", "old"), "backup has the old data", 0);
    t_check(GetFileAttributesW(L"thread_ext_new.tmp") == INVALID_FILE_ATTRIBUTES, "replacement is gone", 0);
    SetLastError(0);
    t_check(!ReplaceFileW(L"thread_ext_missing.tmp", L"thread_ext_bak.tmp", NULL, 0, NULL, NULL),
            "replacing a missing file fails", 0);
    t_out("ReplaceFileW missing target error = ");
    t_out_u(GetLastError());
    t_out("\n");
    DeleteFileW(L"thread_ext_old.tmp");
    DeleteFileW(L"thread_ext_bak.tmp");
}

void start(void)
{
    test_apc();
    test_apc_other_thread();
    test_timers();
    test_suspend();
    test_fibers();
    test_toolhelp();
    test_sysinfo();
    test_misc();
    test_files();
    t_out(t_failures ? "thread_ext: FAILED\n" : "thread_ext: all passed\n");
    ExitProcess(t_failures != 0);
}
