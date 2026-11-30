/* timer.c - waitable timers (NtCreateTimer and family), phase 9a.
 *
 * A timer is a dispatcher object like an event: notification timers stay
 * signaled until set again, synchronization timers are reset by the wait
 * they satisfy. One host thread (not a Windows thread) sleeps until the
 * earliest armed deadline, signals what expired, re-arms periodic timers
 * and queues the completion routine, if any, as an APC to the thread that
 * set the timer, the way the NT kernel does.
 *
 * Due times are kept on CLOCK_MONOTONIC; an absolute due time (system time)
 * is converted once, when the timer is set, so a later clock change does
 * not move it (Windows re-evaluates absolute timers then; nobody relies on
 * that on a desktop).
 *
 * Named timers would need the wbserver; they are refused for now.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define _GNU_SOURCE
#include "wbcore.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <signal.h>

#define WIN_EPOCH_DIFF_100NS 116444736000000000LL

static wb_object *armed;                     /* list of armed timers, through u.timer.next; wb_disp_lock */
static pthread_cond_t timer_cond;
static pthread_once_t timer_once = PTHREAD_ONCE_INIT;
static int thread_started;

static int64_t mono_100ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 10000000 + ts.tv_nsec / 100;
}

static int64_t system_100ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 10000000 + ts.tv_nsec / 100 + WIN_EPOCH_DIFF_100NS;
}

static void unlink_armed(wb_object *t)
{
    for (wb_object **p = &armed; *p; p = &(*p)->u.timer.next)
        if (*p == t) { *p = t->u.timer.next; t->u.timer.next = NULL; return; }
}

/* the timer expired: signal it, queue its routine, re-arm or disarm it */
static void fire_locked(wb_object *t, int64_t now)
{
    t->u.timer.signaled = 1;
    if (t->u.timer.apc && t->u.timer.owner && !t->u.timer.owner->u.thread.exited) {
        int64_t sys = system_100ns();
        wb_apc_queue_locked(t->u.timer.owner, t->u.timer.apc, t->u.timer.apc_ctx,
                            (void *)(uintptr_t)(uint32_t)sys, (void *)(uintptr_t)(uint32_t)((uint64_t)sys >> 32));
    }
    if (t->u.timer.period) {
        int64_t p = (int64_t)t->u.timer.period * 10000;
        t->u.timer.due += p;
        if (t->u.timer.due <= now) t->u.timer.due = now + p;   /* fell behind: do not burst */
    } else {
        unlink_armed(t);
        t->u.timer.active = 0;
        if (t->u.timer.owner) { wb_obj_release(t->u.timer.owner); t->u.timer.owner = NULL; }
    }
}

static void *timer_thread(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&wb_disp_lock);
    for (;;) {
        int64_t now = mono_100ns(), next = INT64_MAX;
        int fired = 0;
        for (wb_object *t = armed, *n; t; t = n) {
            n = t->u.timer.next;
            if (t->u.timer.due <= now) { fire_locked(t, now); fired = 1; }
        }
        if (fired) wb_disp_wake_all();
        for (wb_object *t = armed; t; t = t->u.timer.next)
            if (t->u.timer.due < next) next = t->u.timer.due;
        if (next == INT64_MAX) {
            pthread_cond_wait(&timer_cond, &wb_disp_lock);
        } else {
            struct timespec ts = { (time_t)(next / 10000000), (long)(next % 10000000) * 100 };
            pthread_cond_timedwait(&timer_cond, &wb_disp_lock, &ts);
        }
    }
    return NULL;
}

static void timer_init(void)
{
    pthread_condattr_t a;
    pthread_condattr_init(&a);
    pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
    pthread_cond_init(&timer_cond, &a);
    pthread_condattr_destroy(&a);
}

/* called with wb_disp_lock held */
static int ensure_thread_locked(void)
{
    if (thread_started) return 1;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&attr, 64 * 1024);
    sigset_t all, old;
    sigfillset(&all);
    pthread_sigmask(SIG_BLOCK, &all, &old);                    /* signals go to Windows threads */
    pthread_t pt;
    int ok = pthread_create(&pt, &attr, timer_thread, NULL) == 0;
    pthread_sigmask(SIG_SETMASK, &old, NULL);
    pthread_attr_destroy(&attr);
    thread_started = ok;
    return ok;
}

NTSTATUS wb_NtCreateTimer(PHANDLE TimerHandle, ACCESS_MASK DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes,
                          ULONG TimerType)
{
    (void)DesiredAccess;
    if (!TimerHandle) return STATUS_ACCESS_VIOLATION;
    if (TimerType > 1) return STATUS_INVALID_PARAMETER;
    if (ObjectAttributes && ObjectAttributes->ObjectName && ObjectAttributes->ObjectName->Length)
        return STATUS_NOT_SUPPORTED;                            /* named timers: wbserver, later */
    pthread_once(&timer_once, timer_init);
    wb_object *t = wb_obj_new(WB_OBJ_TIMER);
    if (!t) return STATUS_NO_MEMORY;
    t->u.timer.manual = TimerType == 0;                         /* NotificationTimer */
    NTSTATUS st = wb_handle_alloc(t, TimerHandle);
    wb_obj_release(t);
    return st;
}

NTSTATUS wb_NtOpenTimer(PHANDLE TimerHandle, ACCESS_MASK DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes)
{
    (void)DesiredAccess; (void)ObjectAttributes;
    if (!TimerHandle) return STATUS_ACCESS_VIOLATION;
    return STATUS_OBJECT_NAME_NOT_FOUND;                        /* no named timers exist */
}

/* disarm; with wb_disp_lock held */
static void cancel_locked(wb_object *t)
{
    if (!t->u.timer.active) return;
    unlink_armed(t);
    t->u.timer.active = 0;
    if (t->u.timer.owner) { wb_obj_release(t->u.timer.owner); t->u.timer.owner = NULL; }
}

/* last reference gone (object.c): closing a timer cancels it, as on Windows.
 * The armed list holds no reference, so this unlinks it first. */
void wb_timer_destroy(wb_object *t)
{
    pthread_mutex_lock(&wb_disp_lock);
    cancel_locked(t);
    pthread_mutex_unlock(&wb_disp_lock);
}

NTSTATUS wb_NtSetTimer(HANDLE TimerHandle, PLARGE_INTEGER DueTime, PVOID TimerApcRoutine, PVOID TimerContext,
                       BOOLEAN ResumeTimer, LONG Period, PBOOLEAN PreviousState)
{
    (void)ResumeTimer;                                          /* no sleep states to resume from */
    if (!DueTime) return STATUS_ACCESS_VIOLATION;
    if (Period < 0) return STATUS_INVALID_PARAMETER;
    NTSTATUS st;
    wb_object *t = wb_handle_ref(TimerHandle, WB_OBJ_TIMER, &st);
    if (!t) return st;

    int64_t now = mono_100ns(), due;
    if (DueTime->QuadPart < 0) due = now - DueTime->QuadPart;  /* relative */
    else due = now + (DueTime->QuadPart - system_100ns());     /* absolute system time */
    if (due < now) due = now;

    pthread_mutex_lock(&wb_disp_lock);
    if (PreviousState) *PreviousState = (BOOLEAN)t->u.timer.signaled;
    cancel_locked(t);
    if (!ensure_thread_locked()) { pthread_mutex_unlock(&wb_disp_lock); wb_obj_release(t); return STATUS_NO_MEMORY; }
    t->u.timer.signaled = 0;
    t->u.timer.due = due;
    t->u.timer.period = (uint32_t)Period;
    t->u.timer.apc = TimerApcRoutine;
    t->u.timer.apc_ctx = TimerContext;
    t->u.timer.owner = NULL;
    if (TimerApcRoutine && wb_cur_thread) { t->u.timer.owner = wb_cur_thread; wb_obj_ref(wb_cur_thread); }
    t->u.timer.active = 1;
    t->u.timer.next = armed;
    armed = t;
    pthread_cond_signal(&timer_cond);
    pthread_mutex_unlock(&wb_disp_lock);
    wb_obj_release(t);
    return STATUS_SUCCESS;
}

NTSTATUS wb_NtCancelTimer(HANDLE TimerHandle, PBOOLEAN CurrentState)
{
    NTSTATUS st;
    wb_object *t = wb_handle_ref(TimerHandle, WB_OBJ_TIMER, &st);
    if (!t) return st;
    pthread_mutex_lock(&wb_disp_lock);
    cancel_locked(t);
    if (CurrentState) *CurrentState = (BOOLEAN)t->u.timer.signaled;
    pthread_mutex_unlock(&wb_disp_lock);
    wb_obj_release(t);
    return STATUS_SUCCESS;
}
