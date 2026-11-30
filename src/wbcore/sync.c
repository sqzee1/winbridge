/* sync.c - dispatcher objects (event, mutant, semaphore) and waits.
 *
 * Phase 2 design: one global dispatcher lock + condition variable, the same
 * model early NT used. Correct and simple; a futex/ntsync fast path can
 * replace it later without changing the service interface.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "wbcore.h"

#include <errno.h>
#include <stdlib.h>

pthread_mutex_t wb_disp_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t disp_cond;
static pthread_once_t disp_once = PTHREAD_ONCE_INIT;

#define WIN_EPOCH_DIFF_100NS 116444736000000000LL  /* 1601-01-01 -> 1970-01-01 */
#define MAX_WAIT_OBJECTS 64

static void disp_init(void)
{
    pthread_condattr_t a;
    pthread_condattr_init(&a);
    pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
    pthread_cond_init(&disp_cond, &a);
    pthread_condattr_destroy(&a);
}

void wb_disp_wake_all(void)
{
    pthread_once(&disp_once, disp_init);
    pthread_cond_broadcast(&disp_cond);
}

static void ts_add_100ns(struct timespec *ts, int64_t units)
{
    int64_t ns = ts->tv_nsec + (units % 10000000) * 100;
    ts->tv_sec += units / 10000000 + ns / 1000000000;
    ts->tv_nsec = ns % 1000000000;
    if (ts->tv_nsec < 0) { ts->tv_nsec += 1000000000; ts->tv_sec--; }
}

/* NT timeouts: NULL = infinite, negative = relative (100 ns units),
 * positive = absolute system time (100 ns since 1601). */
int wb_timeout_deadline(const LARGE_INTEGER *t, struct timespec *abs_mono)
{
    if (!t) return 0;
    clock_gettime(CLOCK_MONOTONIC, abs_mono);
    int64_t q = t->QuadPart;
    if (q <= 0) {
        ts_add_100ns(abs_mono, -q);
    } else {
        struct timespec now;
        clock_gettime(CLOCK_REALTIME, &now);
        int64_t now_win = (int64_t)now.tv_sec * 10000000 + now.tv_nsec / 100 + WIN_EPOCH_DIFF_100NS;
        int64_t delta = q - now_win;
        if (delta > 0) ts_add_100ns(abs_mono, delta);
    }
    return 1;
}

int wb_disp_wait_until(const struct timespec *abs_mono)
{
    pthread_once(&disp_once, disp_init);
    if (!abs_mono) return pthread_cond_wait(&disp_cond, &wb_disp_lock);
    return pthread_cond_timedwait(&disp_cond, &wb_disp_lock, abs_mono);
}

/* ---- per-type wait semantics (dispatcher lock held) ---- */

static int is_signaled(wb_object *o)
{
    switch (o->type) {
    case WB_OBJ_EVENT:     return o->u.event.signaled;
    case WB_OBJ_MUTANT:    return o->u.mutant.owner == NULL || o->u.mutant.owner == wb_cur_thread;
    case WB_OBJ_SEMAPHORE: return o->u.sem.count > 0;
    case WB_OBJ_THREAD:    return o->u.thread.remote ? o->u.thread.remote->u.process.exited : o->u.thread.exited;
    case WB_OBJ_PROCESS:   return o->u.process.exited;
    default:               return 0;
    }
}

static void satisfy(wb_object *o)
{
    switch (o->type) {
    case WB_OBJ_EVENT:
        if (!o->u.event.manual) o->u.event.signaled = 0;
        break;
    case WB_OBJ_MUTANT:
        o->u.mutant.owner = wb_cur_thread;
        o->u.mutant.recursion++;
        break;
    case WB_OBJ_SEMAPHORE:
        o->u.sem.count--;
        break;
    default:
        break;
    }
}

static int waitable(wb_object *o)
{
    return o->type == WB_OBJ_EVENT || o->type == WB_OBJ_MUTANT ||
           o->type == WB_OBJ_SEMAPHORE || o->type == WB_OBJ_THREAD || o->type == WB_OBJ_PROCESS;
}

static NTSTATUS wait_objects(wb_object **objs, ULONG n, int wait_all, const LARGE_INTEGER *timeout)
{
    struct timespec deadline;
    int has_deadline = wb_timeout_deadline(timeout, &deadline);
    NTSTATUS st = STATUS_TIMEOUT;

    pthread_mutex_lock(&wb_disp_lock);
    for (;;) {
        if (wait_all) {
            ULONG i;
            for (i = 0; i < n && is_signaled(objs[i]); i++) {}
            if (i == n) {
                for (i = 0; i < n; i++) satisfy(objs[i]);
                st = STATUS_WAIT_0;
                break;
            }
        } else {
            ULONG i;
            for (i = 0; i < n && !is_signaled(objs[i]); i++) {}
            if (i < n) {
                satisfy(objs[i]);
                st = STATUS_WAIT_0 + (NTSTATUS)i;
                break;
            }
        }
        if (wb_disp_wait_until(has_deadline ? &deadline : NULL) == ETIMEDOUT) {
            st = STATUS_TIMEOUT;
            break;
        }
    }
    pthread_mutex_unlock(&wb_disp_lock);
    return st;
}

NTSTATUS wb_NtWaitForSingleObject(HANDLE Handle, BOOLEAN Alertable, PLARGE_INTEGER Timeout)
{
    (void)Alertable; /* no APCs yet: alertable waits behave as non-alertable */
    NTSTATUS st;
    wb_object *o = wb_handle_ref(Handle, 0, &st);
    if (!o) return st;
    if (!waitable(o)) { wb_obj_release(o); return STATUS_OBJECT_TYPE_MISMATCH; }
    st = wait_objects(&o, 1, 0, Timeout);
    wb_obj_release(o);
    return st;
}

NTSTATUS wb_NtWaitForMultipleObjects(ULONG Count, PHANDLE Handles, WAIT_TYPE WaitType,
                                     BOOLEAN Alertable, PLARGE_INTEGER Timeout)
{
    (void)Alertable;
    if (Count == 0 || Count > MAX_WAIT_OBJECTS) return STATUS_INVALID_PARAMETER_1;
    if (WaitType != WaitAll && WaitType != WaitAny) return STATUS_INVALID_PARAMETER;

    wb_object *objs[MAX_WAIT_OBJECTS];
    NTSTATUS st = STATUS_SUCCESS;
    ULONG got = 0;
    for (; got < Count; got++) {
        objs[got] = wb_handle_ref(Handles[got], 0, &st);
        if (!objs[got]) break;
        if (!waitable(objs[got])) { wb_obj_release(objs[got]); st = STATUS_OBJECT_TYPE_MISMATCH; break; }
    }
    if (got == Count)
        st = wait_objects(objs, Count, WaitType == WaitAll, Timeout);
    for (ULONG i = 0; i < got; i++) wb_obj_release(objs[i]);
    return st;
}

static NTSTATUS create_and_publish(wb_object *o, PHANDLE out)
{
    HANDLE h;
    NTSTATUS st = wb_handle_alloc(o, &h);
    wb_obj_release(o); /* table holds the only reference now */
    if (NT_SUCCESS(st)) *out = h;
    return st;
}

static int named(const OBJECT_ATTRIBUTES *oa)
{
    return oa && oa->ObjectName && oa->ObjectName->Length;
}

/* ---- events ---- */

NTSTATUS wb_NtCreateEvent(PHANDLE EventHandle, ACCESS_MASK DesiredAccess,
                          POBJECT_ATTRIBUTES ObjectAttributes, EVENT_TYPE EventType, BOOLEAN InitialState)
{
    (void)DesiredAccess;
    if (!EventHandle) return STATUS_ACCESS_VIOLATION;
    if (named(ObjectAttributes)) return STATUS_NOT_IMPLEMENTED; /* named objects: wbserver, phase 6 */
    if (EventType != NotificationEvent && EventType != SynchronizationEvent) return STATUS_INVALID_PARAMETER;

    wb_object *o = wb_obj_new(WB_OBJ_EVENT);
    if (!o) return STATUS_NO_MEMORY;
    o->u.event.manual = EventType == NotificationEvent;
    o->u.event.signaled = InitialState != 0;
    return create_and_publish(o, EventHandle);
}

static NTSTATUS event_set_state(HANDLE h, int state, PLONG prev)
{
    NTSTATUS st;
    wb_object *o = wb_handle_ref(h, WB_OBJ_EVENT, &st);
    if (!o) return st;
    pthread_mutex_lock(&wb_disp_lock);
    if (prev) *prev = o->u.event.signaled;
    o->u.event.signaled = state;
    if (state) wb_disp_wake_all();
    pthread_mutex_unlock(&wb_disp_lock);
    wb_obj_release(o);
    return STATUS_SUCCESS;
}

NTSTATUS wb_NtSetEvent(HANDLE EventHandle, PLONG PreviousState)   { return event_set_state(EventHandle, 1, PreviousState); }
NTSTATUS wb_NtResetEvent(HANDLE EventHandle, PLONG PreviousState) { return event_set_state(EventHandle, 0, PreviousState); }

/* ---- mutants ---- */

NTSTATUS wb_NtCreateMutant(PHANDLE MutantHandle, ACCESS_MASK DesiredAccess,
                           POBJECT_ATTRIBUTES ObjectAttributes, BOOLEAN InitialOwner)
{
    (void)DesiredAccess;
    if (!MutantHandle) return STATUS_ACCESS_VIOLATION;
    if (named(ObjectAttributes)) return STATUS_NOT_IMPLEMENTED;
    wb_object *o = wb_obj_new(WB_OBJ_MUTANT);
    if (!o) return STATUS_NO_MEMORY;
    if (InitialOwner) {
        o->u.mutant.owner = wb_cur_thread;
        o->u.mutant.recursion = 1;
    }
    return create_and_publish(o, MutantHandle);
}

NTSTATUS wb_NtReleaseMutant(HANDLE MutantHandle, PLONG PreviousCount)
{
    NTSTATUS st;
    wb_object *o = wb_handle_ref(MutantHandle, WB_OBJ_MUTANT, &st);
    if (!o) return st;
    pthread_mutex_lock(&wb_disp_lock);
    if (o->u.mutant.owner != wb_cur_thread) {
        st = STATUS_MUTANT_NOT_OWNED;
    } else {
        /* NT reports the signal state: 1 = free, <= 0 = owned (minus recursion) */
        if (PreviousCount) *PreviousCount = 1 - (LONG)o->u.mutant.recursion;
        if (--o->u.mutant.recursion == 0) {
            o->u.mutant.owner = NULL;
            wb_disp_wake_all();
        }
        st = STATUS_SUCCESS;
    }
    pthread_mutex_unlock(&wb_disp_lock);
    wb_obj_release(o);
    return st;
}

/* ---- semaphores ---- */

NTSTATUS wb_NtCreateSemaphore(PHANDLE SemaphoreHandle, ACCESS_MASK DesiredAccess,
                              POBJECT_ATTRIBUTES ObjectAttributes, LONG InitialCount, LONG MaximumCount)
{
    (void)DesiredAccess;
    if (!SemaphoreHandle) return STATUS_ACCESS_VIOLATION;
    if (named(ObjectAttributes)) return STATUS_NOT_IMPLEMENTED;
    if (MaximumCount <= 0 || InitialCount < 0 || InitialCount > MaximumCount) return STATUS_INVALID_PARAMETER;
    wb_object *o = wb_obj_new(WB_OBJ_SEMAPHORE);
    if (!o) return STATUS_NO_MEMORY;
    o->u.sem.count = InitialCount;
    o->u.sem.max = MaximumCount;
    return create_and_publish(o, SemaphoreHandle);
}

NTSTATUS wb_NtReleaseSemaphore(HANDLE SemaphoreHandle, LONG ReleaseCount, PLONG PreviousCount)
{
    if (ReleaseCount <= 0) return STATUS_INVALID_PARAMETER;
    NTSTATUS st;
    wb_object *o = wb_handle_ref(SemaphoreHandle, WB_OBJ_SEMAPHORE, &st);
    if (!o) return st;
    pthread_mutex_lock(&wb_disp_lock);
    if ((int64_t)o->u.sem.count + ReleaseCount > o->u.sem.max) {
        st = STATUS_SEMAPHORE_LIMIT_EXCEEDED;
    } else {
        if (PreviousCount) *PreviousCount = o->u.sem.count;
        o->u.sem.count += ReleaseCount;
        wb_disp_wake_all();
        st = STATUS_SUCCESS;
    }
    pthread_mutex_unlock(&wb_disp_lock);
    wb_obj_release(o);
    return st;
}

/* Called with the dispatcher lock held when a thread exits.
 * TODO(phase 4): mark owned mutants abandoned (STATUS_ABANDONED_WAIT_0);
 * needs a per-thread owned-mutant list. */
void wb_thread_on_exit_locked(wb_object *t)
{
    (void)t;
    wb_disp_wake_all();
}
