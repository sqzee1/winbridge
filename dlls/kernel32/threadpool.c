/* threadpool.c - the Vista thread pool (work, timers, waits) and the older
 * QueueUserWorkItem / RegisterWaitForSingleObject.
 *
 * One process-wide pool: a FIFO of callbacks served by worker threads
 * created on demand (a new one whenever an item is queued and nobody is
 * idle, up to POOL_MAX). Timers are kept by one timer thread that queues
 * their callbacks when due. Each wait object owns a thread that waits for
 * its handle and its own control event. Environments, cleanup groups and
 * priorities are accepted and ignored.
 *
 * Objects are reference counted: one for the owner (dropped by Close*),
 * one per queued or running callback, so closing an object while its
 * callback runs is safe, as on Windows.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "k32.h"

HANDLE CreateThread(PVOID sa, SIZE_T stack, PVOID start, LPVOID param, DWORD flags, LPDWORD tid);
HANDLE CreateEventW(PVOID sa, BOOL manual, BOOL initial, LPCWSTR name);
BOOL   SetEvent(HANDLE h);
BOOL   CloseHandle(HANDLE h);
BOOL   FreeLibrary(HMODULE m);
BOOL   ReleaseMutex(HANDLE h);
BOOL   ReleaseSemaphore(HANDLE h, LONG n, LONG *prev);
DWORD  WaitForMultipleObjects(DWORD n, const HANDLE *hs, BOOL all, DWORD ms);
DWORD  WaitForSingleObject(HANDLE h, DWORD ms);
void   GetSystemTimePreciseAsFileTime(LPFILETIME ft);
void   QueryUnbiasedInterruptTimePrecise(ULONGLONG *t);
DWORD  GetCurrentThreadId(void);

#define POOL_MAX 128
#define WAIT_TIMEOUT_CODE 0x102u
#define WT_EXECUTEONLYONCE 0x8

typedef struct tp_object tp_object;
typedef struct {                       /* TP_CALLBACK_INSTANCE */
    tp_object *obj;
    HMODULE    free_lib;
    HANDLE     set_event, release_mutex, release_sem;
    LONG       sem_count;
    PRTL_CRITICAL_SECTION leave_cs;
} tp_instance;

enum { TP_WORK, TP_TIMER, TP_WAIT, TP_SIMPLE };

struct tp_object {
    int      kind;
    volatile LONG refs;
    volatile LONG pending;             /* queued + running callbacks */
    PVOID    callback, context;
    /* timer */
    int64_t  due;                      /* 100 ns, interrupt time (monotonic); 0 = not set */
    DWORD    period;
    tp_object *timer_next;
    /* wait */
    HANDLE   wait_handle, control, thread;
    DWORD    tid;                      /* of the wait thread */
    int64_t  wait_timeout;             /* relative 100 ns, -1 = infinite */
    volatile LONG armed, closing;
    ULONG    wait_result;
    /* RegisterWaitForSingleObject */
    ULONG    flags;
    HANDLE   done_event;
};

typedef struct tp_item {
    struct tp_item *next;
    tp_object *obj;
} tp_item;

static RTL_SRWLOCK pool_lock;
static RTL_CONDITION_VARIABLE pool_cv;
static tp_item *queue_head, *queue_tail;
static LONG workers, idle;

static void obj_release(tp_object *o)
{
    if (__atomic_sub_fetch(&o->refs, 1, __ATOMIC_ACQ_REL) == 0) {
        if (o->control) CloseHandle(o->control);
        if (o->thread) CloseHandle(o->thread);
        k32_free(o);
    }
}

static void pending_done(tp_object *o)
{
    if (__atomic_sub_fetch(&o->pending, 1, __ATOMIC_ACQ_REL) == 0) RtlWakeAddressAll((void *)&o->pending);
}

static void wait_callbacks(tp_object *o)
{
    for (;;) {
        LONG p = __atomic_load_n(&o->pending, __ATOMIC_ACQUIRE);
        if (!p) return;
        RtlWaitOnAddress(&o->pending, &p, sizeof(p), NULL);
    }
}

static void run_callback(tp_object *o)
{
    tp_instance inst = { o, 0, 0, 0, 0, 0, 0 };
    switch (o->kind) {
    case TP_WORK:
    case TP_TIMER:
        ((void (*)(void *, void *, void *))o->callback)(&inst, o->context, o);
        break;
    case TP_WAIT:
        ((void (*)(void *, void *, void *, ULONG))o->callback)(&inst, o->context, o, o->wait_result);
        break;
    case TP_SIMPLE:
        ((void (*)(void *, void *))o->callback)(&inst, o->context);
        break;
    }
    if (inst.leave_cs) RtlLeaveCriticalSection(inst.leave_cs);
    if (inst.release_mutex) ReleaseMutex(inst.release_mutex);
    if (inst.release_sem) ReleaseSemaphore(inst.release_sem, inst.sem_count, NULL);
    if (inst.set_event) SetEvent(inst.set_event);
    pending_done(o);
    if (inst.free_lib) FreeLibrary(inst.free_lib);
}

static DWORD __stdcall worker_main(LPVOID unused)
{
    (void)unused;
    RtlAcquireSRWLockExclusive(&pool_lock);
    for (;;) {
        while (!queue_head) {
            idle++;
            RtlSleepConditionVariableSRW(&pool_cv, &pool_lock, NULL, 0);
            idle--;
        }
        tp_item *it = queue_head;
        queue_head = it->next;
        if (!queue_head) queue_tail = NULL;
        RtlReleaseSRWLockExclusive(&pool_lock);

        tp_object *o = it->obj;
        k32_free(it);
        run_callback(o);
        obj_release(o);

        RtlAcquireSRWLockExclusive(&pool_lock);
    }
    return 0;
}

/* the caller has already counted the callback in o->pending */
static BOOL enqueue(tp_object *o)
{
    tp_item *it = k32_alloc(sizeof(*it));
    if (!it) { pending_done(o); SetLastError(ERROR_NOT_ENOUGH_MEMORY); return FALSE; }
    it->obj = o;
    __atomic_add_fetch(&o->refs, 1, __ATOMIC_ACQ_REL);
    RtlAcquireSRWLockExclusive(&pool_lock);
    if (queue_tail) queue_tail->next = it; else queue_head = it;
    queue_tail = it;
    int spawn = !idle && workers < POOL_MAX;
    if (spawn) workers++;
    RtlReleaseSRWLockExclusive(&pool_lock);
    if (spawn) {
        HANDLE t = CreateThread(NULL, 0, (PVOID)worker_main, NULL, 0, NULL);
        if (t) CloseHandle(t);
        else { RtlAcquireSRWLockExclusive(&pool_lock); workers--; RtlReleaseSRWLockExclusive(&pool_lock); }
    }
    RtlWakeConditionVariable(&pool_cv);
    return TRUE;
}

/* drop the queued (not yet running) callbacks of o */
static void cancel_queued(tp_object *o)
{
    tp_item *drop = NULL;
    RtlAcquireSRWLockExclusive(&pool_lock);
    tp_item **pp = &queue_head;
    queue_tail = NULL;
    while (*pp) {
        tp_item *it = *pp;
        if (it->obj == o) { *pp = it->next; it->next = drop; drop = it; continue; }
        queue_tail = it;
        pp = &it->next;
    }
    RtlReleaseSRWLockExclusive(&pool_lock);
    while (drop) {
        tp_item *n = drop->next;
        pending_done(o);
        obj_release(o);
        k32_free(drop);
        drop = n;
    }
}

static tp_object *new_object(int kind, PVOID cb, PVOID ctx)
{
    tp_object *o = k32_alloc(sizeof(*o));
    if (!o) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
    o->kind = kind;
    o->refs = 1;
    o->callback = cb;
    o->context = ctx;
    return o;
}

/* ---------------- work ---------------- */

K32 PVOID CreateThreadpoolWork(PVOID cb, PVOID ctx, PVOID env)
{
    (void)env;
    return new_object(TP_WORK, cb, ctx);
}

K32 void SubmitThreadpoolWork(tp_object *w)
{
    __atomic_add_fetch(&w->pending, 1, __ATOMIC_ACQ_REL);
    enqueue(w);
}

K32 void WaitForThreadpoolWorkCallbacks(tp_object *w, BOOL cancel)
{
    if (cancel) cancel_queued(w);
    wait_callbacks(w);
}

K32 void CloseThreadpoolWork(tp_object *w) { obj_release(w); }

K32 BOOL TrySubmitThreadpoolCallback(PVOID cb, PVOID ctx, PVOID env)
{
    (void)env;
    tp_object *o = new_object(TP_SIMPLE, cb, ctx);
    if (!o) return FALSE;
    o->pending = 1;
    BOOL ok = enqueue(o);
    obj_release(o);                    /* the queued item keeps it alive */
    return ok;
}

typedef DWORD (__stdcall *work_fn)(PVOID);
static void __stdcall simple_bridge(PVOID inst, PVOID ctx)
{
    (void)inst;
    PVOID *pair = ctx;
    work_fn fn = (work_fn)pair[0];
    PVOID arg = pair[1];
    k32_free(pair);
    fn(arg);
}

K32 BOOL QueueUserWorkItem(work_fn fn, PVOID ctx, ULONG flags)
{
    (void)flags;
    PVOID *pair = k32_alloc(2 * sizeof(PVOID));
    if (!pair) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return FALSE; }
    pair[0] = (PVOID)fn;
    pair[1] = ctx;
    if (TrySubmitThreadpoolCallback((PVOID)simple_bridge, pair, NULL)) return TRUE;
    k32_free(pair);
    return FALSE;
}

/* ---------------- callback instance ---------------- */

K32 void FreeLibraryWhenCallbackReturns(tp_instance *i, HMODULE m)          { i->free_lib = m; }
K32 void SetEventWhenCallbackReturns(tp_instance *i, HANDLE e)              { i->set_event = e; }
K32 void ReleaseMutexWhenCallbackReturns(tp_instance *i, HANDLE m)          { i->release_mutex = m; }
K32 void ReleaseSemaphoreWhenCallbackReturns(tp_instance *i, HANDLE s, DWORD n) { i->release_sem = s; i->sem_count = (LONG)n; }
K32 void LeaveCriticalSectionWhenCallbackReturns(tp_instance *i, PRTL_CRITICAL_SECTION cs) { i->leave_cs = cs; }
K32 BOOL CallbackMayRunLong(tp_instance *i)                                 { (void)i; return TRUE; }
K32 void DisassociateCurrentThreadFromCallback(tp_instance *i)              { (void)i; }

/* ---------------- timers ---------------- */

static tp_object *timers;              /* sorted by due time, under pool_lock */
static RTL_CONDITION_VARIABLE timer_cv;
static int timer_thread_started;

/* Wall clock, only to turn an absolute FILETIME into a delay. The coarse
 * GetSystemTimeAsFileTime moves in 15.6 ms steps: the timer thread woke on
 * time, read a stale clock and slept again, so a 1 ms timer fired every
 * 15.6 ms and a 16 ms one every 31 ms (Roblox Studio's physics ran slow). */
static int64_t now_100ns(void)
{
    FILETIME ft;
    GetSystemTimePreciseAsFileTime(&ft);
    return k32_ft64(&ft);
}

/* the timer thread's clock: monotonic, precise (100 ns units) */
static int64_t mono_100ns(void)
{
    ULONGLONG t;
    QueryUnbiasedInterruptTimePrecise(&t);
    return (int64_t)t;
}

static void timer_unlink(tp_object *t)
{
    for (tp_object **pp = &timers; *pp; pp = &(*pp)->timer_next)
        if (*pp == t) { *pp = t->timer_next; break; }
    t->timer_next = NULL;
}

static void timer_insert(tp_object *t)
{
    tp_object **pp = &timers;
    while (*pp && (*pp)->due <= t->due) pp = &(*pp)->timer_next;
    t->timer_next = *pp;
    *pp = t;
}

static DWORD __stdcall timer_main(LPVOID unused)
{
    (void)unused;
    RtlAcquireSRWLockExclusive(&pool_lock);
    for (;;) {
        if (!timers) {
            RtlSleepConditionVariableSRW(&timer_cv, &pool_lock, NULL, 0);
            continue;
        }
        int64_t now = mono_100ns();
        tp_object *t = timers;
        if (t->due > now) {
            LARGE_INTEGER rel = { .QuadPart = -(t->due - now) };
            RtlSleepConditionVariableSRW(&timer_cv, &pool_lock, &rel, 0);
            continue;
        }
        timers = t->timer_next;
        t->timer_next = NULL;
        if (t->period) {                                /* the next one counts from this due time, not from now */
            int64_t p = (int64_t)t->period * 10000;
            t->due += p;
            if (t->due <= now) t->due = now + p;        /* fell behind: skip, do not burst */
            timer_insert(t);
        }
        else t->due = 0;
        RtlReleaseSRWLockExclusive(&pool_lock);
        __atomic_add_fetch(&t->pending, 1, __ATOMIC_ACQ_REL);
        enqueue(t);
        RtlAcquireSRWLockExclusive(&pool_lock);
    }
    return 0;
}

K32 PVOID CreateThreadpoolTimer(PVOID cb, PVOID ctx, PVOID env)
{
    (void)env;
    return new_object(TP_TIMER, cb, ctx);
}

K32 void SetThreadpoolTimer(tp_object *t, const FILETIME *due, DWORD period, DWORD window)
{
    (void)window;
    int start = 0;
    RtlAcquireSRWLockExclusive(&pool_lock);
    if (t->due) timer_unlink(t);
    t->due = 0;
    if (due) {
        int64_t d = k32_ft64(due);
        int64_t now = mono_100ns();
        int64_t wall = d > 0 ? now_100ns() : 0;
        t->due = d < 0 ? now - d : (d && d > wall ? now + (d - wall) : now);
        if (t->due <= 0) t->due = 1;
        t->period = period;
        timer_insert(t);
        if (!timer_thread_started) start = timer_thread_started = 1;
    }
    RtlReleaseSRWLockExclusive(&pool_lock);
    if (start) {
        HANDLE h = CreateThread(NULL, 0, (PVOID)timer_main, NULL, 0, NULL);
        if (h) CloseHandle(h);
    }
    RtlWakeAllConditionVariable(&timer_cv);
}

K32 BOOL IsThreadpoolTimerSet(tp_object *t) { return t->due != 0; }

K32 void WaitForThreadpoolTimerCallbacks(tp_object *t, BOOL cancel)
{
    if (cancel) {
        RtlAcquireSRWLockExclusive(&pool_lock);
        if (t->due) timer_unlink(t);
        t->due = 0;
        RtlReleaseSRWLockExclusive(&pool_lock);
        cancel_queued(t);
    }
    wait_callbacks(t);
}

K32 void CloseThreadpoolTimer(tp_object *t)
{
    RtlAcquireSRWLockExclusive(&pool_lock);
    if (t->due) timer_unlink(t);
    t->due = 0;
    RtlReleaseSRWLockExclusive(&pool_lock);
    obj_release(t);
}

/* ---------------- waits ----------------
 * Each wait object has a thread: it sleeps on its control event, and
 * while armed also on the waited handle. The callback runs on that
 * thread (it is a pool thread like any other for the program). */

static DWORD __stdcall wait_main(LPVOID param)
{
    tp_object *o = param;
    for (;;) {
        if (o->closing) break;
        if (!o->armed) { WaitForSingleObject(o->control, 0xFFFFFFFFu); continue; }
        HANDLE hs[2] = { o->control, o->wait_handle };
        DWORD ms = o->wait_timeout < 0 ? 0xFFFFFFFFu : (DWORD)(o->wait_timeout / 10000);
        DWORD r = WaitForMultipleObjects(2, hs, FALSE, ms);
        if (r == 0) continue;                              /* re-armed, cancelled or closing */
        if (r != 1 && r != WAIT_TIMEOUT_CODE) { o->armed = 0; continue; }
        int timeout = r == WAIT_TIMEOUT_CODE;
        if (o->kind == TP_WAIT) {
            o->armed = 0;                                  /* one shot */
            o->wait_result = timeout ? WAIT_TIMEOUT_CODE : 0;
            __atomic_add_fetch(&o->pending, 1, __ATOMIC_ACQ_REL);
            run_callback(o);
        } else {                                           /* RegisterWaitForSingleObject */
            if (o->flags & WT_EXECUTEONLYONCE) o->armed = 0;
            __atomic_add_fetch(&o->pending, 1, __ATOMIC_ACQ_REL);
            ((void (__stdcall *)(PVOID, BOOLEAN))o->callback)(o->context, (BOOLEAN)timeout);
            pending_done(o);
        }
    }
    if (o->done_event) SetEvent(o->done_event);
    obj_release(o);
    return 0;
}

static BOOL start_wait_thread(tp_object *o)
{
    o->control = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!o->control) return FALSE;
    __atomic_add_fetch(&o->refs, 1, __ATOMIC_ACQ_REL);        /* the thread's reference */
    o->thread = CreateThread(NULL, 0, (PVOID)wait_main, o, 0, &o->tid);
    if (!o->thread) { o->refs--; return FALSE; }
    return TRUE;
}

K32 PVOID CreateThreadpoolWait(PVOID cb, PVOID ctx, PVOID env)
{
    (void)env;
    tp_object *o = new_object(TP_WAIT, cb, ctx);
    if (o && !start_wait_thread(o)) { obj_release(o); return NULL; }
    return o;
}

K32 void SetThreadpoolWait(tp_object *w, HANDLE h, const FILETIME *timeout)
{
    w->armed = 0;
    if (h) {
        int64_t t = -1;
        if (timeout) {
            int64_t d = k32_ft64(timeout);
            t = d < 0 ? -d : (d > now_100ns() ? d - now_100ns() : 0);
        }
        w->wait_handle = h;
        w->wait_timeout = t;
        w->armed = 1;
    }
    SetEvent(w->control);
}

K32 void WaitForThreadpoolWaitCallbacks(tp_object *w, BOOL cancel)
{
    if (cancel) { w->armed = 0; SetEvent(w->control); }
    wait_callbacks(w);
}

K32 void CloseThreadpoolWait(tp_object *w)
{
    w->closing = 1;
    SetEvent(w->control);
    obj_release(w);
}

K32 BOOL RegisterWaitForSingleObject(PHANDLE out, HANDLE h, PVOID cb, PVOID ctx, ULONG ms, ULONG flags)
{
    tp_object *o = new_object(TP_WAIT + 10, cb, ctx);
    if (!o) return FALSE;
    o->wait_handle = h;
    o->wait_timeout = ms == 0xFFFFFFFFu ? -1 : (int64_t)ms * 10000;
    o->flags = flags;
    o->armed = 1;
    if (!start_wait_thread(o)) { obj_release(o); return FALSE; }
    *out = (HANDLE)o;
    return TRUE;
}

K32 BOOL UnregisterWaitEx(HANDLE wait, HANDLE completion)
{
    tp_object *o = (tp_object *)wait;
    if (!o) { SetLastError(ERROR_INVALID_HANDLE); return FALSE; }
    int self = o->tid == GetCurrentThreadId();
    o->armed = 0;
    if (completion && completion != INVALID_HANDLE_VALUE) o->done_event = completion;
    HANDLE thread = o->thread;
    o->closing = 1;
    SetEvent(o->control);
    if (completion == INVALID_HANDLE_VALUE && !self) WaitForSingleObject(thread, 0xFFFFFFFFu);
    obj_release(o);
    return TRUE;
}

K32 BOOL UnregisterWait(HANDLE wait) { return UnregisterWaitEx(wait, NULL); }
