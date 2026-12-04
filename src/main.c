/* winbridge - run a Windows x86-64 PE on Linux.  usage: winbridge prog.exe [args]
 *
 * Boot sequence = what the Windows kernel does before user mode:
 *   1. map ntdll.dll (relocated here if needed) and connect the gate
 *   2. map the exe (no imports: ntdll's loader does that)
 *   3. build PEB + process parameters, main thread object and TEB
 *   4. enter ntdll!LdrInitializeThunk(PEB), which loads DLLs, runs their
 *      initializers and finally calls the exe entry point
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define _GNU_SOURCE
#include "loader/image.h"
#include "wbcore/wbcore.h"
#include "wbcore/server.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <strings.h>
#include <sys/time.h>
#include <sys/syscall.h>
#include <pthread.h>
#include <ucontext.h>
#include <unistd.h>
#include <unistd.h>

extern void wb_gate_entry(void); /* gate.S */

/* configuration block exported by ntdll (dlls/ntdll/ntdll.h: wb_config) */
typedef struct {
    uint32_t version;
    uint32_t flags;
} wb_config;
#define WB_CFG_DEBUG          0x1
#define WB_CFG_ALLOW_MISSING  0x2

static void *map_file(const char *path, int relocate_now)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr, "winbridge: %s: %s\n", path, strerror(errno));
        return NULL;
    }
    void *base;
    size_t size;
    NTSTATUS st = wb_image_map(fd, relocate_now, &base, &size);
    close(fd);
    if (!NT_SUCCESS(st)) {
        fprintf(stderr, "winbridge: %s: cannot map image (0x%08x)\n", path, (uint32_t)st);
        return NULL;
    }
    return base;
}

/* WB_PROF=dir: a sampling profiler. SIGPROF fires every ms of CPU time the
 * process uses; the thread that is running records its instruction pointer.
 * Every 2 s the samples go to dir/prof.<pid> as text lines "tid pc". */
#define PROF_RING (1u << 20)
static struct { uint64_t pc; uint32_t tid; } prof_ring[PROF_RING];
static unsigned prof_head;

static void prof_sig(int sig, siginfo_t *si, void *ctx)
{
    (void)sig; (void)si;
    ucontext_t *uc = ctx;
    unsigned i = __atomic_fetch_add(&prof_head, 1, __ATOMIC_RELAXED) % PROF_RING;
    prof_ring[i].pc = (uint64_t)uc->uc_mcontext.gregs[REG_RIP];
    prof_ring[i].tid = (uint32_t)syscall(SYS_gettid);
}

static void *prof_writer(void *arg)
{
    FILE *f = arg;
    unsigned done = 0;
    for (;;) {
        sleep(2);
        unsigned head = __atomic_load_n(&prof_head, __ATOMIC_RELAXED);
        if (head - done > PROF_RING) done = head - PROF_RING;
        for (; done != head; done++) fprintf(f, "%u %#llx\n", prof_ring[done % PROF_RING].tid, (unsigned long long)prof_ring[done % PROF_RING].pc);
        fflush(f);
    }
    return NULL;
}

static void prof_start(void)
{
    const char *dir = getenv("WB_PROF");
    if (!dir || !*dir) return;
    char path[PATH_MAX];
    snprintf(path, sizeof path, "%s/prof.%d", dir, (int)getpid());
    FILE *f = fopen(path, "w");
    if (!f) return;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = prof_sig;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigaction(SIGPROF, &sa, NULL);
    pthread_t t;
    pthread_create(&t, NULL, prof_writer, f);
    struct itimerval it = { { 0, 1000 }, { 0, 1000 } };
    setitimer(ITIMER_PROF, &it, NULL);
}

/* Task managers that name a process by /proc/<pid>/exe (Mission Center) would list
 * every program as "winbridge": run ourselves again through a link named after the
 * exe, $XDG_CACHE_HOME/winbridge/exe/<hash of our path>/<Name.exe>. A hard link
 * when the cache is on the same filesystem (refreshed when we are rebuilt), else a
 * copy with our size and mtime. WB_DLL_PATH keeps the DLLs and the GUI driver next
 * to the real binary, WB_HOST_EXE is what child processes and the wbserver run.
 * WB_NO_EXE_ALIAS=1 turns it off; any failure just runs on as we are. */
static void exe_alias(char **argv)
{
    if (getenv("WB_NO_EXE_ALIAS")) return;
    char real[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", real, sizeof real - 1);
    if (n <= 0) return;
    real[n] = '\0';
    if (strstr(real, " (deleted)")) return;
    const char *want = strrchr(argv[1], '/');
    want = want ? want + 1 : argv[1];
    size_t wl = strlen(want);
    if (wl < 5 || wl > 200 || strcasecmp(want + wl - 4, ".exe") || strchr(want, '\\')) return;
    const char *have = strrchr(real, '/') + 1;
    if (!strcmp(have, want)) return;                 /* already running as the alias */
    struct stat rs, as;
    if (stat(real, &rs) != 0) return;
    uint64_t h = 1469598103934665603ULL;             /* FNV-1a of our path */
    for (const char *c = real; *c; c++) h = (h ^ (unsigned char)*c) * 1099511628211ULL;
    char dir[PATH_MAX], alias[PATH_MAX], tmp[PATH_MAX];
    const char *cache = getenv("XDG_CACHE_HOME"), *home = getenv("HOME");
    if (cache && *cache) snprintf(dir, sizeof dir, "%s/winbridge/exe/%016llx", cache, (unsigned long long)h);
    else if (home && *home) snprintf(dir, sizeof dir, "%s/.cache/winbridge/exe/%016llx", home, (unsigned long long)h);
    else return;
    for (char *c = dir + 1; *c; c++) if (*c == '/') { *c = 0; mkdir(dir, 0755); *c = '/'; }
    mkdir(dir, 0755);
    if (snprintf(alias, sizeof alias, "%s/%s", dir, want) >= (int)sizeof alias) return;
    int fresh = stat(alias, &as) == 0 &&
                ((as.st_dev == rs.st_dev && as.st_ino == rs.st_ino) ||
                 (as.st_size == rs.st_size && as.st_mtim.tv_sec == rs.st_mtim.tv_sec &&
                  as.st_mtim.tv_nsec == rs.st_mtim.tv_nsec && (as.st_mode & 0111)));
    if (!fresh) {
        snprintf(tmp, sizeof tmp, "%s/.%s.%d", dir, want, (int)getpid());
        unlink(tmp);
        if (link(real, tmp) != 0) {                  /* another filesystem: copy */
            int in = open(real, O_RDONLY | O_CLOEXEC);
            int out = in < 0 ? -1 : open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0755);
            int ok = out >= 0;
            char buf[65536];
            ssize_t r;
            while (ok && (r = read(in, buf, sizeof buf)) > 0) if (write(out, buf, (size_t)r) != r) ok = 0;
            if (ok) {
                struct timespec ts[2] = { rs.st_atim, rs.st_mtim };
                ok = futimens(out, ts) == 0;
            }
            if (out >= 0 && close(out) != 0) ok = 0;
            if (in >= 0) close(in);
            if (!ok) { unlink(tmp); return; }
        }
        if (rename(tmp, alias) != 0) { unlink(tmp); return; }
    }
    char dlls[PATH_MAX];
    snprintf(dlls, sizeof dlls, "%.*s/lib/x86_64-windows", (int)(have - 1 - real), real);
    setenv("WB_DLL_PATH", dlls, 0);                  /* an explicit WB_DLL_PATH wins */
    setenv("WB_HOST_EXE", real, 1);
    argv[0] = alias;
    execv(alias, argv);
    unsetenv("WB_HOST_EXE");                         /* runs on as winbridge */
}

/* Task managers show the program, not the launcher: main() already named the
 * process (comm, 15 bytes) after the exe; /proc/<pid>/cmdline drops our own path,
 * so it reads "/.../RobloxStudioBeta.exe args". argv is not used after this. */
static void set_process_name(int argc, char **argv)
{
    char *start = argv[0], *end = argv[argc - 1] + strlen(argv[argc - 1]) + 1;
    for (int i = 1; i < argc; i++) if (argv[i] != argv[i - 1] + strlen(argv[i - 1]) + 1) return;   /* not one block */
    size_t skip = strlen(argv[0]) + 1, len = (size_t)(end - start) - skip;
    memmove(start, start + skip, len);
    memset(start + len, 0, skip);
    for (int i = 0; i < argc; i++) argv[i] = NULL;
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--server")) {   /* wbserver (started by the first client) */
        if (wb_prefix_init() < 0) return 1;
        return wb_server_main();
    }
    if (argc < 2) {
        fprintf(stderr, "usage: %s program.exe [args]\n", argv[0]);
        return 2;
    }
    exe_alias(argv);                              /* may run us again under the exe's name */
    { const char *t = getenv("WB_TRACE"); wb_trace = !t ? 0 : !strcmp(t, "fail") ? 2 : !strcmp(t, "main") ? 3 : !strcmp(t, "slow") ? 4 : 1; }
    if (getenv("WB_PTRACER")) prctl(PR_SET_PTRACER, PR_SET_PTRACER_ANY, 0, 0, 0);   /* lets a debugger or profiler attach */
    { const char *b = strrchr(argv[1], '/'); prctl(PR_SET_NAME, b ? b + 1 : argv[1], 0, 0, 0); }   /* before any thread */
    prof_start();
    signal(SIGPIPE, SIG_IGN);                     /* writes to closed pipes return STATUS_PIPE_BROKEN */
    if (wb_child_init() < 0) {                    /* started by CreateProcess in another WinBridge? */
        fprintf(stderr, "winbridge: bad startup data from the parent process\n");
        return 1;
    }
    if (wb_prefix_init() < 0) {
        fprintf(stderr, "winbridge: cannot create the prefix at %s\n", wb_prefix_dir());
        return 1;
    }
    wb_child_install_handles();                   /* handles inherited from the creator, at their values */
    wb_child_start_control(wb_child_take_ctl_fd());   /* DuplicateHandle from the creator */
    if (wb_kuser_init() < 0) {
        fprintf(stderr, "winbridge: cannot map KUSER_SHARED_DATA at 0x7ffe0000\n");
        return 1;
    }

    char ntdll_path[PATH_MAX + 16];
    snprintf(ntdll_path, sizeof ntdll_path, "%s/ntdll.dll", wb_builtin_dir());
    void *ntdll = map_file(ntdll_path, 1);
    if (!ntdll) return 1;

    void **gate = wb_image_export(ntdll, "__wb_gate");
    wb_config *cfg = wb_image_export(ntdll, "__wb_config");
    void *ldr_init = wb_image_export(ntdll, "LdrInitializeThunk");
    wb_rtl_user_thread_start = wb_image_export(ntdll, "RtlUserThreadStart");
    wb_ki_user_exception_dispatcher = wb_image_export(ntdll, "KiUserExceptionDispatcher");
    if (!gate || !cfg || !ldr_init || !wb_rtl_user_thread_start || !wb_ki_user_exception_dispatcher) {
        fprintf(stderr, "winbridge: ntdll.dll is missing WinBridge boot exports\n");
        return 1;
    }
    *gate = (void *)wb_gate_entry;
    cfg->flags = (getenv("WB_DEBUG") ? WB_CFG_DEBUG : 0) |
                 (getenv("WB_ALLOW_MISSING") ? WB_CFG_ALLOW_MISSING : 0);

    void *exe = map_file(argv[1], 0);
    if (!exe) return 1;

    if (wb_signal_init() < 0) {
        fprintf(stderr, "winbridge: cannot install signal handlers\n");
        return 1;
    }
    if (wb_peb_init(exe, argc - 1, argv + 1) < 0 || wb_thread_init_main() < 0) {
        fprintf(stderr, "winbridge: process environment setup failed\n");
        return 1;
    }

    set_process_name(argc, argv);
    wb_child_wait_resume();                 /* CREATE_SUSPENDED: until the parent resumes us */
    wb_thread_run_main(ldr_init, wb_peb()); /* does not return */
    return 0;
}
