/* tp_timer.c - thread pool timers fire at their period: 1 ms, 5 ms and
 * 16 ms periodic timers, measured with QueryPerformanceCounter. The timer
 * thread once read the 15.6 ms KUSER_SHARED_DATA clock, and a 1 ms timer
 * fired every 15.6 ms (Roblox Studio's physics ran in slow motion).
 * The bounds are loose so a loaded machine still passes.
 * Output must match tests/expected/tp_timer.out.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include <windows.h>
#include "testlib.h"

TESTLIB_CRT

#define TICKS 50

static volatile LONG count;
static HANDLE done;

static VOID CALLBACK on_tick(PTP_CALLBACK_INSTANCE inst, PVOID ctx, PTP_TIMER t)
{
    (void)inst; (void)ctx; (void)t;
    if (InterlockedIncrement(&count) == TICKS) SetEvent(done);
}

/* average period in microseconds */
static unsigned long long run(DWORD period_ms)
{
    LARGE_INTEGER f, a, b;
    QueryPerformanceFrequency(&f);
    count = 0;
    ResetEvent(done);
    PTP_TIMER t = CreateThreadpoolTimer(on_tick, NULL, NULL);
    ULARGE_INTEGER u;
    u.QuadPart = (ULONGLONG)(-10000LL * period_ms);
    FILETIME due = { u.LowPart, u.HighPart };
    QueryPerformanceCounter(&a);
    SetThreadpoolTimer(t, &due, period_ms, 0);
    WaitForSingleObject(done, 20000);
    QueryPerformanceCounter(&b);
    SetThreadpoolTimer(t, NULL, 0, 0);
    WaitForThreadpoolTimerCallbacks(t, TRUE);
    CloseThreadpoolTimer(t);
    return (unsigned long long)((b.QuadPart - a.QuadPart) * 1000000 / f.QuadPart) / TICKS;
}

void start(void)
{
    done = CreateEventW(NULL, TRUE, FALSE, NULL);
    unsigned long long us = run(1);
    t_check(us >= 900 && us < 4000, "periodic 1 ms timer ticks about every 1 ms", us);
    us = run(5);
    t_check(us >= 4500 && us < 9000, "periodic 5 ms timer ticks about every 5 ms", us);
    us = run(16);
    t_check(us >= 15000 && us < 22000, "periodic 16 ms timer ticks about every 16 ms", us);
    ExitProcess(t_failures != 0);
}
