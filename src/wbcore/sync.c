/* sync.c - dispatcher objects (event, mutant, semaphore) and waits.
 *
 * Phase 2 design: one global dispatcher lock + condition variable, the same
 * model early NT used. Correct and simple; a futex/ntsync fast path can
 * replace it later without changing the service interface.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define _GNU_SOURCE
#include "wbcore.h"
#include "server.h"

#include <limits.h>
#include <linux/futex.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <errno.h>
#include <stdlib.h>
#include <string.h>

pthread_mutex_t wb_disp_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t disp_cond;
_Atomic uint32_t wb_disp_gen;
static atomic_int futex_waiters;   /* threads in a mixed wait (futex on wb_disp_gen) */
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
    atomic_fetch_add(&wb_disp_gen, 1);
    if (atomic_load(&futex_waiters))
        syscall(SYS_futex, &wb_disp_gen, FUTEX_WAKE_PRIVATE, INT_MAX, NULL, NULL, 0);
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
    case WB_OBJ_IOCP:      return o->u.iocp.count > 0;
    case WB_OBJ_TIMER:     return o->u.timer.signaled;
    default:               return 0;
    }
}

/* returns 1 when it took a mutant its last owner abandoned */
static int satisfy(wb_object *o)
{
    int ab = 0;
    switch (o->type) {
    case WB_OBJ_EVENT:
        if (!o->u.event.manual) o->u.event.signaled = 0;
        break;
    case WB_OBJ_MUTANT:
        o->u.mutant.owner = wb_cur_thread;
        o->u.mutant.recursion++;
        ab = o->u.mutant.abandoned;
        o->u.mutant.abandoned = 0;
        break;
    case WB_OBJ_SEMAPHORE:
        o->u.sem.count--;
        break;
    case WB_OBJ_TIMER:
        if (!o->u.timer.manual) o->u.timer.signaled = 0;
        break;
    default:
        break;
    }
    return ab;
}

static int waitable(wb_object *o)
{
    return o->type == WB_OBJ_EVENT || o->type == WB_OBJ_MUTANT ||
           o->type == WB_OBJ_SEMAPHORE || o->type == WB_OBJ_THREAD || o->type == WB_OBJ_PROCESS ||
           o->type == WB_OBJ_IOCP || o->type == WB_OBJ_TIMER;
}

static NTSTATUS wait_local(wb_object **objs, ULONG n, int wait_all, int alertable, const LARGE_INTEGER *timeout)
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
                int ab = 0;
                for (i = 0; i < n; i++) ab |= satisfy(objs[i]);
                st = ab ? STATUS_ABANDONED_WAIT_0 : STATUS_WAIT_0;
                break;
            }
        } else {
            ULONG i;
            for (i = 0; i < n && !is_signaled(objs[i]); i++) {}
            if (i < n) {
                st = (satisfy(objs[i]) ? STATUS_ABANDONED_WAIT_0 : STATUS_WAIT_0) + (NTSTATUS)i;
                break;
            }
        }
        if (alertable && wb_apc_pending_locked()) { st = STATUS_USER_APC; break; }
        if (wb_disp_wait_until(has_deadline ? &deadline : NULL) == ETIMEDOUT) {
            st = STATUS_TIMEOUT;
            break;
        }
    }
    pthread_mutex_unlock(&wb_disp_lock);
    return st;
}

/* ---- waits that include named (wbserver) objects ----
 *
 * Each round, with the dispatcher lock held: check the local objects, then
 * let the server try the shared ones atomically (WBS_TRY_WAIT). Nothing
 * signaled: sleep with futex_waitv on wb_disp_gen and on the generation
 * word of every shared object, values read before the checks, so a change
 * after the check makes the sleep return at once.
 * WaitAll over local + shared objects is atomic for each side but not
 * across the two (local ones are satisfied right after the server's). */

struct wb_futex_waitv { uint64_t val, uaddr; uint32_t flags, reserved; };
#define WB_FUTEX2_SIZE_U32 0x02
#define WB_FUTEX2_PRIVATE  128
#ifndef SYS_futex_waitv
#define SYS_futex_waitv 449
#endif

static int futex_sleep(struct wb_futex_waitv *w, unsigned n, const struct timespec *deadline)
{
    static int no_waitv;
    if (!no_waitv) {
        long r = syscall(SYS_futex_waitv, w, n, 0, deadline, CLOCK_MONOTONIC);
        if (r >= 0 || errno != ENOSYS) return r < 0 && errno == ETIMEDOUT ? ETIMEDOUT : 0;
        no_waitv = 1;                     /* kernel < 5.16: poll every 5 ms */
    }
    struct timespec now, step = { 0, 5 * 1000 * 1000 };
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (deadline && (now.tv_sec > deadline->tv_sec ||
                     (now.tv_sec == deadline->tv_sec && now.tv_nsec >= deadline->tv_nsec)))
        return ETIMEDOUT;
    syscall(SYS_futex, (void *)(uintptr_t)w[0].uaddr, FUTEX_WAIT_PRIVATE, (uint32_t)w[0].val, &step, NULL, 0);
    return 0;
}

static uint32_t cur_tid(void)
{
    return wb_cur_thread ? wb_cur_thread->u.thread.tid : 0;
}

static NTSTATUS server_try(wb_object **objs, const ULONG *idx, ULONG k, int wait_all, ULONG *hit, int *abandoned)
{
    wbs_req rq;
    wbs_rsp rs;
    memset(&rq, 0, sizeof rq);
    rq.op = WBS_TRY_WAIT;
    rq.flags = wait_all ? WBS_F_WAIT_ALL : 0;
    rq.tid = cur_tid();
    rq.n = k;
    for (ULONG j = 0; j < k; j++) rq.ids[j] = objs[idx[j]]->sid;
    NTSTATUS st = wbs_call(&rq, -1, &rs, NULL);
    if (!NT_SUCCESS(st)) return st;
    if (rs.index < 0) return STATUS_TIMEOUT;
    *hit = idx[rs.index];
    *abandoned = rs.abandoned != 0;
    return STATUS_SUCCESS;
}

static NTSTATUS wait_mixed(wb_object **objs, ULONG n, int wait_all, int alertable, const LARGE_INTEGER *timeout)
{
    struct timespec deadline;
    int has_deadline = wb_timeout_deadline(timeout, &deadline);
    struct wb_futex_waitv w[MAX_WAIT_OBJECTS + 1];
    ULONG shared[MAX_WAIT_OBJECTS], ns = 0;
    for (ULONG i = 0; i < n; i++) if (objs[i]->sid > 0) shared[ns++] = i;

    atomic_fetch_add(&futex_waiters, 1);
    NTSTATUS st;
    for (;;) {
        pthread_mutex_lock(&wb_disp_lock);
        w[0] = (struct wb_futex_waitv){ atomic_load(&wb_disp_gen), (uintptr_t)&wb_disp_gen,
                                        WB_FUTEX2_SIZE_U32 | WB_FUTEX2_PRIVATE, 0 };
        for (ULONG j = 0; j < ns; j++) {
            volatile uint32_t *g = wbs_gen(objs[shared[j]]->sid);
            w[j + 1] = (struct wb_futex_waitv){ __atomic_load_n(g, __ATOMIC_SEQ_CST), (uintptr_t)g, WB_FUTEX2_SIZE_U32, 0 };
        }

        ULONG hit = 0;
        int ab = 0;
        if (wait_all) {
            ULONG i;
            for (i = 0; i < n && (objs[i]->sid > 0 || is_signaled(objs[i])); i++) {}
            st = i < n ? STATUS_TIMEOUT : server_try(objs, shared, ns, 1, &hit, &ab);
            if (st == STATUS_SUCCESS) {
                for (i = 0; i < n; i++) if (objs[i]->sid <= 0) ab |= satisfy(objs[i]);
                st = ab ? STATUS_ABANDONED_WAIT_0 : STATUS_WAIT_0;
            }
        } else {
            /* lowest index wins, like Windows: shared objects below the
             * first signaled local one go to the server first */
            ULONG first_local;
            for (first_local = 0; first_local < n &&
                 (objs[first_local]->sid > 0 || !is_signaled(objs[first_local])); first_local++) {}
            ULONG k = 0;
            while (k < ns && shared[k] < first_local) k++;
            st = k ? server_try(objs, shared, k, 0, &hit, &ab) : STATUS_TIMEOUT;
            if (st == STATUS_SUCCESS) {
                st = (ab ? STATUS_ABANDONED_WAIT_0 : STATUS_WAIT_0) + (NTSTATUS)hit;
            } else if (st == STATUS_TIMEOUT && first_local < n) {
                st = (satisfy(objs[first_local]) ? STATUS_ABANDONED_WAIT_0 : STATUS_WAIT_0) + (NTSTATUS)first_local;
            }
        }
        if (st == STATUS_TIMEOUT && alertable && wb_apc_pending_locked()) st = STATUS_USER_APC;
        pthread_mutex_unlock(&wb_disp_lock);
        if (st != STATUS_TIMEOUT) break;
        if (futex_sleep(w, ns + 1, has_deadline ? &deadline : NULL) == ETIMEDOUT) { st = STATUS_TIMEOUT; break; }
    }
    atomic_fetch_sub(&futex_waiters, 1);
    return st;
}

static NTSTATUS wait_objects(wb_object **objs, ULONG n, int wait_all, int alertable, const LARGE_INTEGER *timeout)
{
    /* an APC already queued wins over signaled objects, as on Windows */
    if (alertable) {
        pthread_mutex_lock(&wb_disp_lock);
        int pending = wb_apc_pending_locked();
        pthread_mutex_unlock(&wb_disp_lock);
        if (pending) return STATUS_USER_APC;
    }
    for (ULONG i = 0; i < n; i++)
        if (objs[i]->sid > 0) return wait_mixed(objs, n, wait_all, alertable, timeout);
    return wait_local(objs, n, wait_all, alertable, timeout);
}

NTSTATUS wb_NtWaitForSingleObject(HANDLE Handle, BOOLEAN Alertable, PLARGE_INTEGER Timeout)
{
    NTSTATUS st;
    wb_object *o = wb_handle_ref(Handle, 0, &st);
    if (!o) return st;
    if (!waitable(o)) { wb_obj_release(o); return STATUS_OBJECT_TYPE_MISMATCH; }
    st = wait_objects(&o, 1, 0, Alertable, Timeout);
    wb_obj_release(o);
    return st;
}

NTSTATUS wb_NtWaitForMultipleObjects(ULONG Count, PHANDLE Handles, WAIT_TYPE WaitType,
                                     BOOLEAN Alertable, PLARGE_INTEGER Timeout)
{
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
        st = wait_objects(objs, Count, WaitType == WaitAll, Alertable, Timeout);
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

/* ---- named objects: kept by the wbserver ---- */

/* create (open=0) or open a named object; returns the server status,
 * STATUS_OBJECT_NAME_EXISTS included */
static NTSTATUS named_object(int open, uint32_t wtype, wb_obj_type otype, const OBJECT_ATTRIBUTES *oa,
                             int64_t a, int64_t b, PHANDLE out)
{
    wbs_req rq;
    wbs_rsp rs;
    memset(&rq, 0, sizeof rq);
    rq.op = open ? WBS_OPEN : WBS_CREATE;
    rq.type = wtype;
    rq.tid = cur_tid();
    rq.a = a;
    rq.b = b;
    if (oa->Attributes & OBJ_OPENIF) rq.flags |= WBS_F_OPEN_IF;
    NTSTATUS st = wbs_name_from_oa(oa, rq.name, &rq.name_len);
    if (!NT_SUCCESS(st)) return st;
    st = wbs_call(&rq, -1, &rs, NULL);
    if (!NT_SUCCESS(st)) return st;

    wb_object *o = wb_obj_new(otype);
    if (!o) { wbs_close(rs.id); return STATUS_NO_MEMORY; }
    o->sid = rs.id;
    NTSTATUS hs = create_and_publish(o, out);      /* failure: the release closes the id */
    wb_handle_apply_oa(hs, out, oa);
    return NT_SUCCESS(hs) ? st : hs;
}

/* simple request on a shared object (ids[0] = sid) */
static NTSTATUS shared_op(wb_object *o, uint32_t op, int64_t a, LONG *value)
{
    wbs_req rq;
    wbs_rsp rs;
    memset(&rq, 0, sizeof rq);
    rq.op = op;
    rq.tid = cur_tid();
    rq.a = a;
    rq.ids[0] = o->sid;
    NTSTATUS st = wbs_call(&rq, -1, &rs, NULL);
    if (NT_SUCCESS(st) && value) *value = (LONG)rs.value;
    return st;
}

static NTSTATUS open_named(uint32_t wtype, wb_obj_type otype, PHANDLE h, POBJECT_ATTRIBUTES oa)
{
    if (!h) return STATUS_ACCESS_VIOLATION;
    if (!named(oa)) return STATUS_OBJECT_NAME_INVALID;
    return named_object(1, wtype, otype, oa, 0, 0, h);
}

/* ---- events ---- */

NTSTATUS wb_NtCreateEvent(PHANDLE EventHandle, ACCESS_MASK DesiredAccess,
                          POBJECT_ATTRIBUTES ObjectAttributes, EVENT_TYPE EventType, BOOLEAN InitialState)
{
    (void)DesiredAccess;
    if (!EventHandle) return STATUS_ACCESS_VIOLATION;
    if (EventType != NotificationEvent && EventType != SynchronizationEvent) return STATUS_INVALID_PARAMETER;
    if (named(ObjectAttributes))
        return named_object(0, WBS_EVENT, WB_OBJ_EVENT, ObjectAttributes,
                            EventType == NotificationEvent, InitialState != 0, EventHandle);

    wb_object *o = wb_obj_new(WB_OBJ_EVENT);
    if (!o) return STATUS_NO_MEMORY;
    o->u.event.manual = EventType == NotificationEvent;
    o->u.event.signaled = InitialState != 0;
    return wb_handle_apply_oa(create_and_publish(o, EventHandle), EventHandle, ObjectAttributes);
}

NTSTATUS wb_NtOpenEvent(PHANDLE EventHandle, ACCESS_MASK DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes)
{
    (void)DesiredAccess;
    return open_named(WBS_EVENT, WB_OBJ_EVENT, EventHandle, ObjectAttributes);
}

static NTSTATUS event_set_state(HANDLE h, uint32_t op, PLONG prev)
{
    NTSTATUS st;
    wb_object *o = wb_handle_ref(h, WB_OBJ_EVENT, &st);
    if (!o) return st;
    if (o->sid > 0) {
        st = shared_op(o, op, 0, prev);
        wb_obj_release(o);
        return st;
    }
    pthread_mutex_lock(&wb_disp_lock);
    if (prev) *prev = o->u.event.signaled;
    /* PulseEvent: waiters wake and re-check; best effort, as Windows documents it */
    o->u.event.signaled = op == WBS_EVENT_SET;
    if (op != WBS_EVENT_RESET) wb_disp_wake_all();
    pthread_mutex_unlock(&wb_disp_lock);
    wb_obj_release(o);
    return STATUS_SUCCESS;
}

NTSTATUS wb_NtSetEvent(HANDLE EventHandle, PLONG PreviousState)   { return event_set_state(EventHandle, WBS_EVENT_SET, PreviousState); }
NTSTATUS wb_NtResetEvent(HANDLE EventHandle, PLONG PreviousState) { return event_set_state(EventHandle, WBS_EVENT_RESET, PreviousState); }
NTSTATUS wb_NtPulseEvent(HANDLE EventHandle, PLONG PreviousState) { return event_set_state(EventHandle, WBS_EVENT_PULSE, PreviousState); }

/* ---- mutants ----
 * Every local mutant is on one list (its own lock, taken inside the
 * dispatcher lock, never the other way round), so a thread that exits
 * can find the ones it still owns and abandon them: the next thread to
 * take one gets STATUS_ABANDONED_WAIT_0 + index. Mutants shared with the
 * wbserver are abandoned there. */

static pthread_mutex_t mutant_lock = PTHREAD_MUTEX_INITIALIZER;
static wb_object *mutants;

static void mutant_link(wb_object *o)
{
    pthread_mutex_lock(&mutant_lock);
    o->u.mutant.prev = NULL;
    o->u.mutant.next = mutants;
    if (mutants) mutants->u.mutant.prev = o;
    mutants = o;
    pthread_mutex_unlock(&mutant_lock);
}

void wb_mutant_destroy(wb_object *o)
{
    pthread_mutex_lock(&mutant_lock);
    if (o->u.mutant.prev) o->u.mutant.prev->u.mutant.next = o->u.mutant.next;
    else if (mutants == o) mutants = o->u.mutant.next;
    if (o->u.mutant.next) o->u.mutant.next->u.mutant.prev = o->u.mutant.prev;
    pthread_mutex_unlock(&mutant_lock);
}

NTSTATUS wb_NtCreateMutant(PHANDLE MutantHandle, ACCESS_MASK DesiredAccess,
                           POBJECT_ATTRIBUTES ObjectAttributes, BOOLEAN InitialOwner)
{
    (void)DesiredAccess;
    if (!MutantHandle) return STATUS_ACCESS_VIOLATION;
    if (named(ObjectAttributes))
        return named_object(0, WBS_MUTANT, WB_OBJ_MUTANT, ObjectAttributes, InitialOwner != 0, 0, MutantHandle);
    wb_object *o = wb_obj_new(WB_OBJ_MUTANT);
    if (!o) return STATUS_NO_MEMORY;
    if (InitialOwner) {
        o->u.mutant.owner = wb_cur_thread;
        o->u.mutant.recursion = 1;
    }
    mutant_link(o);
    return wb_handle_apply_oa(create_and_publish(o, MutantHandle), MutantHandle, ObjectAttributes);
}

NTSTATUS wb_NtOpenMutant(PHANDLE MutantHandle, ACCESS_MASK DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes)
{
    (void)DesiredAccess;
    return open_named(WBS_MUTANT, WB_OBJ_MUTANT, MutantHandle, ObjectAttributes);
}

NTSTATUS wb_NtReleaseMutant(HANDLE MutantHandle, PLONG PreviousCount)
{
    NTSTATUS st;
    wb_object *o = wb_handle_ref(MutantHandle, WB_OBJ_MUTANT, &st);
    if (!o) return st;
    if (o->sid > 0) {
        st = shared_op(o, WBS_MUTANT_RELEASE, 0, PreviousCount);
        wb_obj_release(o);
        return st;
    }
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
    if (MaximumCount <= 0 || InitialCount < 0 || InitialCount > MaximumCount) return STATUS_INVALID_PARAMETER;
    if (named(ObjectAttributes))
        return named_object(0, WBS_SEMAPHORE, WB_OBJ_SEMAPHORE, ObjectAttributes, InitialCount, MaximumCount,
                            SemaphoreHandle);
    wb_object *o = wb_obj_new(WB_OBJ_SEMAPHORE);
    if (!o) return STATUS_NO_MEMORY;
    o->u.sem.count = InitialCount;
    o->u.sem.max = MaximumCount;
    return wb_handle_apply_oa(create_and_publish(o, SemaphoreHandle), SemaphoreHandle, ObjectAttributes);
}

NTSTATUS wb_NtOpenSemaphore(PHANDLE SemaphoreHandle, ACCESS_MASK DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes)
{
    (void)DesiredAccess;
    return open_named(WBS_SEMAPHORE, WB_OBJ_SEMAPHORE, SemaphoreHandle, ObjectAttributes);
}

NTSTATUS wb_NtReleaseSemaphore(HANDLE SemaphoreHandle, LONG ReleaseCount, PLONG PreviousCount)
{
    if (ReleaseCount <= 0) return STATUS_INVALID_PARAMETER;
    NTSTATUS st;
    wb_object *o = wb_handle_ref(SemaphoreHandle, WB_OBJ_SEMAPHORE, &st);
    if (!o) return st;
    if (o->sid > 0) {
        st = shared_op(o, WBS_SEM_RELEASE, ReleaseCount, PreviousCount);
        wb_obj_release(o);
        return st;
    }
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

/* Called with the dispatcher lock held when a thread exits: the local
 * mutants it still owns are abandoned. Named mutants are abandoned by the
 * wbserver when the whole process goes away. */
void wb_thread_on_exit_locked(wb_object *t)
{
    pthread_mutex_lock(&mutant_lock);
    for (wb_object *m = mutants; m; m = m->u.mutant.next) {
        if (m->sid > 0 || m->u.mutant.owner != t) continue;
        m->u.mutant.owner = NULL;
        m->u.mutant.recursion = 0;
        m->u.mutant.abandoned = 1;
    }
    pthread_mutex_unlock(&mutant_lock);
    wb_disp_wake_all();
}

/* ---- host-internal events (window.c message queues) ---- */

void wb_event_signal(wb_object *ev, int state)
{
    pthread_mutex_lock(&wb_disp_lock);
    ev->u.event.signaled = state;
    if (state) wb_disp_wake_all();
    pthread_mutex_unlock(&wb_disp_lock);
}

/* NtSetEvent on an object the caller already holds (I/O completion) */
void wb_event_set_obj(wb_object *ev)
{
    if (ev->sid > 0) { shared_op(ev, WBS_EVENT_SET, 0, NULL); return; }
    wb_event_signal(ev, 1);
}

/* wait until signaled or the CLOCK_MONOTONIC deadline; 1 = signaled */
int wb_event_wait(wb_object *ev, const struct timespec *deadline)
{
    int got = 1;
    pthread_mutex_lock(&wb_disp_lock);
    while (!ev->u.event.signaled) {
        if (wb_disp_wait_until(deadline) == ETIMEDOUT) { got = ev->u.event.signaled; break; }
    }
    if (got && !ev->u.event.manual) ev->u.event.signaled = 0;
    pthread_mutex_unlock(&wb_disp_lock);
    return got;
}

/* ---------------- address waits ----------------
 * A plain futex on a 32-bit word of the process. ntdll builds
 * RtlWaitOnAddress (any size, hashed onto sequence words), SRW locks,
 * condition variables and run-once on top of these two services. */

NTSTATUS wb_NtWbFutexWait(PVOID Address, ULONG Expected, PLARGE_INTEGER Timeout)
{
    if (!Address || ((uintptr_t)Address & 3)) return STATUS_INVALID_PARAMETER;
    struct timespec deadline;
    int has_deadline = wb_timeout_deadline(Timeout, &deadline);
    for (;;) {
        long r = syscall(SYS_futex, Address, FUTEX_WAIT_BITSET_PRIVATE, Expected,
                         has_deadline ? &deadline : NULL, NULL, FUTEX_BITSET_MATCH_ANY);
        if (r == 0) return STATUS_SUCCESS;
        if (errno == EAGAIN) return STATUS_SUCCESS;        /* value already changed */
        if (errno == ETIMEDOUT) return STATUS_TIMEOUT;
        if (errno == EFAULT) return STATUS_ACCESS_VIOLATION;
        if (errno != EINTR) return STATUS_INVALID_PARAMETER;
    }
}

NTSTATUS wb_NtWbFutexWake(PVOID Address, ULONG Count)
{
    if (!Address || ((uintptr_t)Address & 3)) return STATUS_INVALID_PARAMETER;
    syscall(SYS_futex, Address, FUTEX_WAKE_PRIVATE, Count > INT_MAX ? INT_MAX : (int)Count, NULL, NULL, 0);
    return STATUS_SUCCESS;
}

/* Signal an event, mutex or semaphore, then wait. Windows does both as one
 * step; here a waiter may run between the two, which callers cannot rely
 * on not happening anyway (the wait itself can be satisfied late). */
NTSTATUS wb_NtSignalAndWaitForSingleObject(HANDLE SignalHandle, HANDLE WaitHandle, BOOLEAN Alertable,
                                           PLARGE_INTEGER Timeout)
{
    NTSTATUS st = wb_NtSetEvent(SignalHandle, NULL);
    if (st == STATUS_OBJECT_TYPE_MISMATCH) st = wb_NtReleaseMutant(SignalHandle, NULL);
    if (st == STATUS_OBJECT_TYPE_MISMATCH) st = wb_NtReleaseSemaphore(SignalHandle, 1, NULL);
    if (!NT_SUCCESS(st)) return st;
    return wb_NtWaitForSingleObject(WaitHandle, Alertable, Timeout);
}

/* ---- inheritance: an unnamed object a child inherits moves to the wbserver ----
 * From then on both processes see one state. A thread of this process
 * already asleep on the local state is not moved: it wakes on the next
 * local change only (objects are normally inherited right after they
 * are created). */
NTSTATUS wb_sync_share(wb_object *o)
{
    wbs_req rq;
    wbs_rsp rs;
    memset(&rq, 0, sizeof rq);
    rq.op = WBS_CREATE;
    rq.flags = WBS_F_ANON;
    rq.tid = cur_tid();
    pthread_mutex_lock(&wb_disp_lock);
    if (o->sid > 0) { pthread_mutex_unlock(&wb_disp_lock); return STATUS_SUCCESS; }
    switch (o->type) {
    case WB_OBJ_EVENT:
        rq.type = WBS_EVENT;
        rq.a = o->u.event.manual;
        rq.b = o->u.event.signaled;
        break;
    case WB_OBJ_MUTANT:
        rq.type = WBS_MUTANT;
        rq.a = o->u.mutant.owner != NULL;
        if (o->u.mutant.owner) rq.tid = o->u.mutant.owner->u.thread.tid;
        break;
    case WB_OBJ_SEMAPHORE:
        rq.type = WBS_SEMAPHORE;
        rq.a = o->u.sem.count;
        rq.b = o->u.sem.max;
        break;
    default:
        pthread_mutex_unlock(&wb_disp_lock);
        return STATUS_OBJECT_TYPE_MISMATCH;
    }
    NTSTATUS st = wbs_call(&rq, -1, &rs, NULL);
    if (NT_SUCCESS(st)) o->sid = rs.id;
    pthread_mutex_unlock(&wb_disp_lock);
    return st;
}
