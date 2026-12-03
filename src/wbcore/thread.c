/* thread.c - threads, process exit, timing services.
 *
 * One pthread per Windows thread. Each gets its own TEB in GS.
 * Windows code never sees the pthread: it only runs between
 * wb_call_entry() and the thread's exit path.
 *
 * Exiting from inside Windows code (NtTerminateThread on self) uses
 * longjmp back to the host frame that started the thread: pthread_exit
 * would try to unwind PE frames, which have no DWARF unwind info.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define _GNU_SOURCE
#include "wbcore.h"

#include <errno.h>
#include <limits.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <linux/futex.h>
#include <time.h>
#include "wb/context.h"

int wb_call_entry(void *entry, void *arg1, void *arg2); /* call_entry.S: entry(rcx=arg1, rdx=arg2) */

void *wb_rtl_user_thread_start;

__thread wb_object *wb_cur_thread;
static int alive_threads;                 /* protected by wb_disp_lock */
static wb_object *live_threads;           /* running threads, through u.thread.next_live; wb_disp_lock */

static void live_add_locked(wb_object *t)
{
    t->u.thread.next_live = live_threads;
    live_threads = t;
}

/* thread_ctl.c: NtOpenThread by id; returns a new reference or NULL */
wb_object *wb_thread_find(uint32_t tid)
{
    wb_object *found = NULL;
    pthread_mutex_lock(&wb_disp_lock);
    for (wb_object *t = live_threads; t; t = t->u.thread.next_live)
        if (t->u.thread.tid == tid) { found = t; wb_obj_ref(t); break; }
    pthread_mutex_unlock(&wb_disp_lock);
    return found;
}

void wb_thread_enum_locked(void (*cb)(wb_object *t, void *ctx), void *ctx)
{
    for (wb_object *t = live_threads; t; t = t->u.thread.next_live) cb(t, ctx);
}

static void live_remove_locked(wb_object *t)
{
    for (wb_object **p = &live_threads; *p; p = &(*p)->u.thread.next_live)
        if (*p == t) { *p = t->u.thread.next_live; return; }
}

#define DEFAULT_STACK (1u << 20)

__attribute__((noreturn)) void wb_process_exit(int code)
{
    wb_registry_save();
    wb_stats_dump();
    fflush(NULL);
    wb_child_report_exit(code);                   /* full 32-bit code to a WinBridge parent */
    _exit(code);
}

/* Thread is done: signal waiters, drop its self-reference, end the
 * process if it was the last one (Windows semantics). */
static void thread_finish(wb_object *t, NTSTATUS code)
{
    pthread_mutex_lock(&wb_disp_lock);
    t->u.thread.exited = 1;
    t->u.thread.exit_code = code;
    t->u.thread.entered = 0;
    live_remove_locked(t);
    for (struct wb_apc *a = t->u.thread.apc_head, *n; a; a = n) { n = a->next; free(a); }
    t->u.thread.apc_head = t->u.thread.apc_tail = NULL;
    wb_thread_on_exit_locked(t);
    int last = --alive_threads == 0;
    pthread_mutex_unlock(&wb_disp_lock);

    wb_cur_thread = NULL;
    wb_obj_release(t);
    if (last) wb_process_exit(code);
}

int wb_thread_init_main(void)
{
    wb_object *t = wb_obj_new(WB_OBJ_THREAD);
    if (!t) return -1;
    t->u.thread.pt = pthread_self();
    t->u.thread.tid = (uint32_t)syscall(SYS_gettid);
    t->u.thread.started = 1;
    t->u.thread.teb = wb_teb_create();
    if (!t->u.thread.teb || wb_signal_thread_init() < 0) { wb_obj_release(t); return -1; }
    wb_cur_thread = t;
    alive_threads = 1;
    live_add_locked(t);
    return 0;
}

NTSTATUS wb_thread_run_main(void *entry, void *peb)
{
    wb_object *t = wb_cur_thread;
    volatile NTSTATUS code;

    t->u.thread.entered = 1;
    if (setjmp(t->u.thread.exit_jmp) == 0)
        code = wb_call_entry(entry, peb, NULL);   /* ntdll!LdrInitializeThunk */
    else
        code = t->u.thread.exit_code;

    thread_finish(t, code);  /* exits the process if this was the last thread */
    pthread_exit(NULL);      /* host frames only: safe to unwind */
}

static void *thread_main(void *p)
{
    wb_object *t = p;
    volatile NTSTATUS code;

    wb_cur_thread = t;
    t->u.thread.tid = (uint32_t)syscall(SYS_gettid);
    t->u.thread.teb = wb_teb_create();
    if (!t->u.thread.teb || wb_signal_thread_init() < 0) {
        fprintf(stderr, "winbridge: TEB/signal stack setup failed for new thread\n");
        thread_finish(t, STATUS_NO_MEMORY);
        return NULL;
    }

    pthread_mutex_lock(&wb_disp_lock);
    t->u.thread.started = 1;             /* creator waits for this: tid/TEB are now valid */
    live_add_locked(t);
    wb_disp_wake_all();
    /* On Windows a new thread first goes through LdrInitializeThunk and the
     * DLL_THREAD_ATTACH calls, so the creator is nearly always back from
     * CreateThread before the start routine runs. Code relies on that: DXVK
     * starts threads in a constructor's initializer list and they read
     * members initialized after them. Hold the start routine until then. */
    while (t->u.thread.suspend_count || !t->u.thread.released) wb_disp_wait_until(NULL);
    t->u.thread.entered = 1;
    pthread_mutex_unlock(&wb_disp_lock);

    /* Like Windows: every thread enters user mode through
     * ntdll!RtlUserThreadStart(start, arg), which sets up static TLS and
     * runs DLL_THREAD_ATTACH before the start routine. */
    if (setjmp(t->u.thread.exit_jmp) == 0)
        code = wb_rtl_user_thread_start
             ? wb_call_entry(wb_rtl_user_thread_start, t->u.thread.start, t->u.thread.arg)
             : wb_call_entry(t->u.thread.start, t->u.thread.arg, NULL);
    else
        code = t->u.thread.exit_code;

    thread_finish(t, code);
    return NULL;
}

NTSTATUS wb_NtCreateThreadEx(PHANDLE ThreadHandle, ACCESS_MASK DesiredAccess,
                             POBJECT_ATTRIBUTES ObjectAttributes, HANDLE ProcessHandle,
                             PVOID StartRoutine, PVOID Argument, ULONG CreateFlags,
                             SIZE_T ZeroBits, SIZE_T StackSize, SIZE_T MaximumStackSize,
                             PVOID AttributeList)
{
    (void)DesiredAccess; (void)ObjectAttributes; (void)ZeroBits; (void)AttributeList;
    if (!ThreadHandle) return STATUS_ACCESS_VIOLATION;
    if (ProcessHandle != NtCurrentProcess()) return STATUS_NOT_IMPLEMENTED; /* remote threads */
    if (!StartRoutine) return STATUS_INVALID_PARAMETER;

    size_t stack = StackSize > MaximumStackSize ? StackSize : MaximumStackSize;
    if (stack < DEFAULT_STACK) stack = DEFAULT_STACK;
    long ps = sysconf(_SC_PAGESIZE);
    stack = (stack + (size_t)ps - 1) & ~((size_t)ps - 1);

    wb_object *t = wb_obj_new(WB_OBJ_THREAD);   /* this ref belongs to the running thread */
    if (!t) return STATUS_NO_MEMORY;
    t->u.thread.start = StartRoutine;
    t->u.thread.arg = Argument;
    t->u.thread.stack_size = stack;
    t->u.thread.suspend_count = (CreateFlags & THREAD_CREATE_FLAGS_CREATE_SUSPENDED) ? 1 : 0;

    HANDLE h;
    NTSTATUS st = wb_handle_alloc(t, &h);
    if (!NT_SUCCESS(st)) { wb_obj_release(t); return st; }

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&attr, stack < (size_t)PTHREAD_STACK_MIN ? (size_t)PTHREAD_STACK_MIN : stack);

    pthread_mutex_lock(&wb_disp_lock);
    alive_threads++;
    pthread_mutex_unlock(&wb_disp_lock);

    int err = pthread_create(&t->u.thread.pt, &attr, thread_main, t);
    pthread_attr_destroy(&attr);
    if (err) {
        pthread_mutex_lock(&wb_disp_lock);
        alive_threads--;
        pthread_mutex_unlock(&wb_disp_lock);
        wb_NtClose(h);
        wb_obj_release(t);
        return STATUS_NO_MEMORY;
    }

    /* wait until the thread published its id and TEB, so callers can
     * query ClientId right away (CreateThread returns the thread id) */
    pthread_mutex_lock(&wb_disp_lock);
    while (!t->u.thread.started && !t->u.thread.exited) wb_disp_wait_until(NULL);
    t->u.thread.released = 1;
    wb_disp_wake_all();
    pthread_mutex_unlock(&wb_disp_lock);

    *ThreadHandle = h;
    return STATUS_SUCCESS;
}

NTSTATUS wb_NtQueryInformationThread(HANDLE ThreadHandle, ULONG ThreadInformationClass, PVOID ThreadInformation,
                                     ULONG ThreadInformationLength, PULONG ReturnLength)
{
    if (ThreadInformationClass == 1 /* ThreadTimes */) {
        if (ThreadInformationLength != 32) return STATUS_INFO_LENGTH_MISMATCH;
        if (!ThreadInformation) return STATUS_ACCESS_VIOLATION;
        NTSTATUS st;
        wb_object *t = wb_handle_ref(ThreadHandle, WB_OBJ_THREAD, &st);
        if (!t) return st;
        char path[64];
        pthread_mutex_lock(&wb_disp_lock);
        wb_object *rp = t->u.thread.remote;
        if (rp) snprintf(path, sizeof path, "/proc/%d/stat", (int)rp->u.process.pid);
        else snprintf(path, sizeof path, "/proc/self/task/%u/stat", t->u.thread.tid);
        pthread_mutex_unlock(&wb_disp_lock);
        wb_obj_release(t);
        int64_t times[4] = { 0 };
        if (!NT_SUCCESS(wb_stat_times(path, times))) memset(times, 0, sizeof times);   /* thread gone: no times left */
        memcpy(ThreadInformation, times, sizeof times);
        if (ReturnLength) *ReturnLength = sizeof times;
        return STATUS_SUCCESS;
    }
    if (ThreadInformationClass != ThreadBasicInformation) return STATUS_NOT_IMPLEMENTED;
    if (ThreadInformationLength != sizeof(THREAD_BASIC_INFORMATION)) return STATUS_INFO_LENGTH_MISMATCH;
    if (!ThreadInformation) return STATUS_ACCESS_VIOLATION;

    NTSTATUS st;
    wb_object *t = wb_handle_ref(ThreadHandle, WB_OBJ_THREAD, &st);
    if (!t) return st;

    THREAD_BASIC_INFORMATION info;
    memset(&info, 0, sizeof info);
    pthread_mutex_lock(&wb_disp_lock);
    wb_object *rp = t->u.thread.remote;              /* main thread of a child process */
    if (rp) info.ExitStatus = rp->u.process.exited ? rp->u.process.exit_code : STATUS_PENDING;
    else info.ExitStatus = t->u.thread.exited ? t->u.thread.exit_code : STATUS_PENDING; /* = STILL_ACTIVE */
    info.TebBaseAddress = rp ? NULL : t->u.thread.teb;
    info.ClientId.UniqueProcess = (HANDLE)(uintptr_t)(rp ? rp->u.process.pid : getpid());
    info.ClientId.UniqueThread = (HANDLE)(uintptr_t)t->u.thread.tid;
    info.AffinityMask = 1;
    {
        cpu_set_t set;
        CPU_ZERO(&set);
        if (!rp && sched_getaffinity((pid_t)t->u.thread.tid, sizeof set, &set) == 0) {
            info.AffinityMask = 0;
            for (int i = 0; i < 64; i++) if (CPU_ISSET(i, &set)) info.AffinityMask |= 1ULL << i;
        }
    }
    info.Priority = info.BasePriority = 8;
    pthread_mutex_unlock(&wb_disp_lock);
    wb_obj_release(t);

    memcpy(ThreadInformation, &info, sizeof info);
    if (ReturnLength) *ReturnLength = sizeof info;
    return STATUS_SUCCESS;
}

NTSTATUS wb_NtResumeThread(HANDLE ThreadHandle, PULONG PreviousSuspendCount)
{
    NTSTATUS st;
    wb_object *t = wb_handle_ref(ThreadHandle, WB_OBJ_THREAD, &st);
    if (!t) return st;
    pthread_mutex_lock(&wb_disp_lock);
    if (PreviousSuspendCount) *PreviousSuspendCount = t->u.thread.suspend_count;
    /* an exited thread stays put: one stopped by NtTerminateProcess(NULL) is only parked */
    if (!t->u.thread.exited && t->u.thread.suspend_count && --t->u.thread.suspend_count == 0) {
        if (t->u.thread.remote) wb_resume_remote(t);  /* CREATE_SUSPENDED child process */
        wb_disp_wake_all();
        syscall(SYS_futex, &t->u.thread.suspend_count, FUTEX_WAKE_PRIVATE, INT_MAX, NULL, NULL, 0);
    }
    pthread_mutex_unlock(&wb_disp_lock);
    wb_obj_release(t);
    return STATUS_SUCCESS;
}

NTSTATUS wb_NtTerminateThread(HANDLE ThreadHandle, NTSTATUS ExitStatus)
{
    wb_object *self = wb_cur_thread;
    int is_self = ThreadHandle == NULL || ThreadHandle == NtCurrentThread();

    if (!is_self) {
        NTSTATUS st;
        wb_object *t = wb_handle_ref(ThreadHandle, WB_OBJ_THREAD, &st);
        if (!t) return st;
        is_self = t == self;
        wb_obj_release(t);
        if (!is_self) return STATUS_NOT_IMPLEMENTED; /* killing another thread: later, needs signals */
    }
    if (!self) return STATUS_INVALID_HANDLE;

    self->u.thread.exit_code = ExitStatus;
    longjmp(self->u.thread.exit_jmp, 1);
}

NTSTATUS wb_NtTerminateProcess(HANDLE ProcessHandle, NTSTATUS ExitStatus)
{
    if (ProcessHandle == NtCurrentProcess()) {
        if (ExitStatus && getenv("WB_DEBUG"))
            fprintf(stderr, "winbridge: process %d exits with %#x\n", (int)getpid(), (unsigned)ExitStatus);
        wb_process_exit(ExitStatus);
    }
    if (ProcessHandle == NULL) {               /* all threads but me (ExitProcess, before DLL detach) */
        wb_terminate_other_threads(ExitStatus);
        return STATUS_SUCCESS;
    }
    extern NTSTATUS wb_terminate_other(HANDLE h, NTSTATUS code);
    return wb_terminate_other(ProcessHandle, ExitStatus);
}

NTSTATUS wb_NtDelayExecution(BOOLEAN Alertable, PLARGE_INTEGER DelayInterval)
{
    if (!DelayInterval) return STATUS_ACCESS_VIOLATION;
    struct timespec deadline;
    int timed = wb_timeout_deadline(DelayInterval, &deadline);
    if (Alertable && wb_cur_thread) {           /* SleepEx(..., TRUE): wake up for APCs */
        NTSTATUS st = STATUS_SUCCESS;
        pthread_mutex_lock(&wb_disp_lock);
        for (;;) {
            if (wb_apc_pending_locked()) { st = STATUS_USER_APC; break; }
            if (wb_disp_wait_until(timed ? &deadline : NULL) == ETIMEDOUT) break;
        }
        pthread_mutex_unlock(&wb_disp_lock);
        return st;
    }
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &deadline, NULL) == EINTR) {}
    return STATUS_SUCCESS;
}

NTSTATUS wb_NtYieldExecution(void)
{
    sched_yield();
    return STATUS_SUCCESS;
}

#define QPC_FREQUENCY 10000000LL /* 10 MHz, what modern Windows reports */

NTSTATUS wb_NtQueryPerformanceCounter(PLARGE_INTEGER PerformanceCounter, PLARGE_INTEGER PerformanceFrequency)
{
    if (!PerformanceCounter) return STATUS_ACCESS_VIOLATION;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    PerformanceCounter->QuadPart = (int64_t)ts.tv_sec * QPC_FREQUENCY + ts.tv_nsec / 100;
    if (PerformanceFrequency) PerformanceFrequency->QuadPart = QPC_FREQUENCY;
    return STATUS_SUCCESS;
}
