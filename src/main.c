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
    { const char *t = getenv("WB_TRACE"); wb_trace = !t ? 0 : !strcmp(t, "fail") ? 2 : !strcmp(t, "main") ? 3 : !strcmp(t, "slow") ? 4 : 1; }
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

    wb_child_wait_resume();                 /* CREATE_SUSPENDED: until the parent resumes us */
    wb_thread_run_main(ldr_init, wb_peb()); /* does not return */
    return 0;
}
