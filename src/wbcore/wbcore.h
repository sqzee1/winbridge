/* wbcore.h - internal interfaces of the user-space NT "kernel".
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef WB_WBCORE_H
#define WB_WBCORE_H

#include "wb/nttypes.h"
#include "ntsvc_impl.h"   /* generated: wb_Nt* prototypes */

#include <pthread.h>
#include <setjmp.h>
#include <stdatomic.h>
#include <time.h>

/* ---------------- objects ---------------- */

typedef enum {
    WB_OBJ_FILE = 1,
    WB_OBJ_EVENT,
    WB_OBJ_MUTANT,
    WB_OBJ_SEMAPHORE,
    WB_OBJ_THREAD,
    WB_OBJ_SECTION,
    WB_OBJ_KEY,
    WB_OBJ_PROCESS,
} wb_obj_type;

typedef struct wb_object wb_object;

typedef struct {
    pthread_t   pt;
    uint32_t    tid;
    int         started;
    int         exited;
    NTSTATUS    exit_code;
    uint32_t    suspend_count;
    void       *teb;
    void       *start;
    void       *arg;
    size_t      stack_size;
    jmp_buf     exit_jmp;     /* NtTerminateThread(self) unwinds to here */
    wb_object  *remote;       /* main thread of a child process (process object) */
} wb_thread_state;

struct wb_object {
    wb_obj_type type;
    atomic_int  refs;
    union {
        struct {
            int   fd;
            int   owns_fd;
            char *path;            /* Unix path (NULL for std streams / pipes) */
            int   is_dir;
            int   is_pipe;
            int   append;          /* FILE_APPEND_DATA without FILE_WRITE_DATA */
            int   delete_on_close;
            /* directory enumeration (NtQueryDirectoryFile) */
            char **names;
            size_t nnames, pos;
            WCHAR *mask;
        } file;
        struct { int manual; int signaled; } event;
        struct { wb_object *owner; uint32_t recursion; } mutant;
        struct { int32_t count, max; } sem;
        struct { wb_object *file; } section;   /* SEC_IMAGE only, for now */
        struct { struct rkey *key; } key;      /* registry.c */
        struct {                               /* process.c */
            int      pid;
            int      self;                     /* the current process */
            int      exited;
            NTSTATUS exit_code;
            int      killed;                   /* TerminateProcess: exit code is forced */
            NTSTATUS forced_code;
            int      status_fd, resume_fd;
        } process;
        wb_thread_state thread;
    } u;
};

wb_object *wb_obj_new(wb_obj_type type);
void       wb_obj_ref(wb_object *o);
void       wb_obj_release(wb_object *o);

/* Handle table. Handles are multiples of 4, like on Windows. */
NTSTATUS   wb_handle_alloc(wb_object *o, HANDLE *out);           /* takes its own ref */
wb_object *wb_handle_ref(HANDLE h, wb_obj_type want, NTSTATUS *st); /* want=0: any type */

/* ---------------- dispatcher (waits) ---------------- */

extern pthread_mutex_t wb_disp_lock;
void wb_disp_wake_all(void);          /* call with wb_disp_lock held */
int  wb_timeout_deadline(const LARGE_INTEGER *t, struct timespec *abs_mono); /* 0 = infinite */
int  wb_disp_wait_until(const struct timespec *abs_mono_or_null); /* returns ETIMEDOUT or 0 */

/* ---------------- threads / process ---------------- */

extern __thread wb_object *wb_cur_thread;

int  wb_thread_init_main(void);                     /* object + TEB for the initial thread */
NTSTATUS wb_thread_run_main(void *entry, void *peb); /* never returns normally */
extern void *wb_rtl_user_thread_start;              /* ntdll!RtlUserThreadStart, set at boot */
void wb_thread_on_exit_locked(wb_object *t);        /* release mutants etc. */
__attribute__((noreturn)) void wb_process_exit(int code);

/* ---------------- process environment ---------------- */

int   wb_peb_init(void *image_base, int argc, char **argv);
void *wb_peb(void);
void *wb_teb(void);
void *wb_teb_create(void);           /* TEB for the calling thread, loads GS */

/* ---------------- files ---------------- */

NTSTATUS wb_file_from_fd(int fd, int owns_fd, HANDLE *out);
NTSTATUS wb_errno_to_status(int err);

void     wb_file_destroy(wb_object *o);     /* close fd, delete-on-close, free enumeration */

/* ---------------- processes (process.c) ---------------- */

/* Startup data handed to a child process by its creator. */
typedef struct {
    WCHAR  *cmdline;
    WCHAR  *cwd;
    WCHAR  *env;
    size_t  env_bytes;
} wb_startup_info;

extern wb_startup_info *wb_startup;        /* NULL: started from the Linux shell */
int  wb_child_init(void);                  /* read WB_STARTUP_FD & co, if any */
void wb_child_wait_resume(void);           /* CREATE_SUSPENDED: block until resumed */
void wb_child_report_exit(int code);       /* full 32-bit exit code to the parent */
NTSTATUS wb_resume_remote(wb_object *thread);

/* ---------------- registry (registry.c) ---------------- */

void wb_registry_save(void);                /* write dirty hives (process exit, NtFlushKey) */
void wb_key_release(wb_object *o);

/* ---------------- prefix (prefix.c) ---------------- */

int         wb_prefix_init(void);
const char *wb_prefix_dir(void);
const char *wb_user_name(void);

/* ---------------- system (kuser.c) ---------------- */

int  wb_kuser_init(void);                   /* KUSER_SHARED_DATA at 0x7FFE0000 + updater thread */
void wb_unix_time_to_nt(const struct timespec *ts, LARGE_INTEGER *out);

/* ---------------- paths (path.c) ---------------- */

const char *wb_builtin_dir(void);
NTSTATUS wb_nt_path_to_unix(const OBJECT_ATTRIBUTES *oa, char *out, size_t outsz);
int      wb_unix_to_dos_path(const char *unix_path, char *out, size_t outsz);
int      wb_utf16_to_utf8(const WCHAR *in, size_t n, char *out, size_t outsz);
int      wb_utf8_to_utf16(const char *in, WCHAR *out, size_t outsz);

/* ---------------- memory ---------------- */

/* Register an image mapped by the loader (whole range committed). */
void     wb_vm_register_image(void *base, size_t size);
/* Remove an image region registered above; unmaps it. */
NTSTATUS wb_vm_unmap_image(void *base);
/* mprotect + bookkeeping for a range inside an image or allocation. */
NTSTATUS wb_vm_protect_range(void *addr, size_t len, ULONG win_prot, ULONG *old);
int      wb_win_prot_to_posix(ULONG win_prot, int *posix);

/* Signal-safe (trylock) queries for the fault handler. */
int      wb_vm_is_windows_code(void *ip);    /* inside memory the NT memory manager owns */
int      wb_vm_take_guard(void *addr);       /* PAGE_GUARD hit: clear guard, return 1 */

/* ---------------- exceptions (signal.c) ---------------- */

extern void *wb_ki_user_exception_dispatcher;   /* ntdll export, set at boot */
int wb_signal_init(void);
int wb_signal_thread_init(void);                /* alternate stack, per thread */

/* ---------------- diagnostics ---------------- */

extern int wb_trace;   /* WB_TRACE=1: log every gate call */
void wb_stats_dump(void);

#endif
