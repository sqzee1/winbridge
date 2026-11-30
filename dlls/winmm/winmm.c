/* winmm.c - multimedia timers on kernel32 thread-pool timers (Qt's
 * precise timers use timeSetEvent), plus the time functions. No sound.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "wb/minidll.h"

typedef void (__stdcall *LPTIMECALLBACK)(UINT id, UINT msg, DWORD_PTR user, DWORD_PTR r1, DWORD_PTR r2);
typedef struct { DWORD dwLowDateTime, dwHighDateTime; } FILETIME;

IMPORT DWORD  GetTickCount(void);
IMPORT HANDLE CreateThreadpoolTimer(void *cb, void *ctx, void *env);
IMPORT void   SetThreadpoolTimer(HANDLE timer, FILETIME *due, DWORD period, DWORD window);
IMPORT void   WaitForThreadpoolTimerCallbacks(HANDLE timer, BOOL cancel);
IMPORT void   CloseThreadpoolTimer(HANDLE timer);
IMPORT BOOL   SetEvent(HANDLE);
IMPORT BOOL   PulseEvent(HANDLE);
IMPORT void   AcquireSRWLockExclusive(void *);
IMPORT void   ReleaseSRWLockExclusive(void *);

#define TIME_ONESHOT              0x0000
#define TIME_PERIODIC             0x0001
#define TIME_CALLBACK_EVENT_SET   0x0010
#define TIME_CALLBACK_EVENT_PULSE 0x0020
#define TIME_KILL_SYNCHRONOUS     0x0100
#define TIMERR_NOERROR  0
#define TIMERR_NOCANDO  97
#define MMSYSERR_INVALPARAM 11

#define MAX_TIMERS 64

struct mm_timer {
    UINT id;
    UINT flags;
    LPTIMECALLBACK cb;          /* or the event handle with TIME_CALLBACK_EVENT_* */
    DWORD_PTR user;
    HANDLE tp;
};

static struct mm_timer timers[MAX_TIMERS];
static void *timers_lock;
static UINT next_id;

static void __stdcall timer_fired(void *instance, void *ctx, HANDLE tp)
{
    (void)instance; (void)tp;
    struct mm_timer *t = ctx;
    if (t->flags & TIME_CALLBACK_EVENT_SET) SetEvent((HANDLE)t->cb);
    else if (t->flags & TIME_CALLBACK_EVENT_PULSE) PulseEvent((HANDLE)t->cb);
    else t->cb(t->id, 0, t->user, 0, 0);
}

EXPORT UINT timeSetEvent(UINT delay, UINT resolution, LPTIMECALLBACK cb, DWORD_PTR user, UINT flags)
{
    (void)resolution;
    if (!cb || !delay) return 0;
    AcquireSRWLockExclusive(&timers_lock);
    struct mm_timer *t = NULL;
    for (int i = 0; i < MAX_TIMERS; i++) if (!timers[i].id) { t = &timers[i]; break; }
    if (!t) { ReleaseSRWLockExclusive(&timers_lock); return 0; }
    if (++next_id == 0) next_id = 1;
    t->id = next_id;
    t->flags = flags;
    t->cb = cb;
    t->user = user;
    t->tp = CreateThreadpoolTimer((void *)timer_fired, t, NULL);
    if (!t->tp) { t->id = 0; ReleaseSRWLockExclusive(&timers_lock); return 0; }
    UINT id = t->id;
    ReleaseSRWLockExclusive(&timers_lock);

    LONGLONG due = -(LONGLONG)delay * 10000;          /* relative, 100 ns units */
    FILETIME ft = { (DWORD)due, (DWORD)((ULONGLONG)due >> 32) };
    SetThreadpoolTimer(t->tp, &ft, (flags & TIME_PERIODIC) ? delay : 0, 0);
    return id;
}

EXPORT UINT timeKillEvent(UINT id)
{
    if (!id) return MMSYSERR_INVALPARAM;
    AcquireSRWLockExclusive(&timers_lock);
    struct mm_timer *t = NULL;
    for (int i = 0; i < MAX_TIMERS; i++) if (timers[i].id == id) { t = &timers[i]; break; }
    if (!t) { ReleaseSRWLockExclusive(&timers_lock); return MMSYSERR_INVALPARAM; }
    HANDLE tp = t->tp;
    t->tp = NULL;
    ReleaseSRWLockExclusive(&timers_lock);

    SetThreadpoolTimer(tp, NULL, 0, 0);
    WaitForThreadpoolTimerCallbacks(tp, TRUE);
    CloseThreadpoolTimer(tp);
    t->id = 0;                                        /* slot free only after the last callback */
    return TIMERR_NOERROR;
}

EXPORT DWORD timeGetTime(void) { return GetTickCount(); }
EXPORT UINT timeBeginPeriod(UINT ms) { return ms ? TIMERR_NOERROR : TIMERR_NOCANDO; }
EXPORT UINT timeEndPeriod(UINT ms) { return ms ? TIMERR_NOERROR : TIMERR_NOCANDO; }

typedef struct { UINT wPeriodMin, wPeriodMax; } TIMECAPS;

EXPORT UINT timeGetDevCaps(TIMECAPS *caps, UINT size)
{
    if (!caps || size < sizeof *caps) return MMSYSERR_INVALPARAM;
    caps->wPeriodMin = 1;
    caps->wPeriodMax = 1000000;
    return TIMERR_NOERROR;
}

EXPORT BOOL PlaySoundW(LPCWSTR sound, HANDLE module, DWORD flags) { (void)sound; (void)module; (void)flags; return FALSE; }
