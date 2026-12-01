/* shellopen.c - NtWbUnixCall(WB_UNIX_SHELL): URLs open in the host's
 * browser (see wb/shellinfo.h).
 *
 * The program is found in this order: $WB_BROWSER, xdg-open, wslview, and
 * under WSL the Windows explorer.exe, which opens a URL in the default
 * Windows browser. It runs in a new session through a double fork, so it
 * neither becomes our child nor inherits our descriptors, and nothing
 * passes through a shell.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define _GNU_SOURCE
#include "wbcore.h"
#include "wb/shellinfo.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define ERROR_FILE_NOT_FOUND_  2
#define ERROR_ACCESS_DENIED_   5
#define ERROR_NO_ASSOCIATION_  1155

/* http:, https: or mailto:, no control characters or spaces */
static int url_ok(const char *u, size_t n)
{
    static const char *const schemes[] = { "http:", "https:", "mailto:" };
    int scheme = 0;
    for (size_t i = 0; i < sizeof schemes / sizeof *schemes; i++) {
        size_t k = strlen(schemes[i]);
        if (n > k && !strncasecmp(u, schemes[i], k)) scheme = 1;
    }
    if (!scheme) return 0;
    for (size_t i = 0; i < n; i++)
        if ((unsigned char)u[i] <= 0x20 || u[i] == 0x7F) return 0;
    return 1;
}

/* path of an executable named prog in $PATH, or prog itself if it has a slash */
static int find_exe(const char *prog, char *out, size_t cap)
{
    if (strchr(prog, '/')) {
        if (access(prog, X_OK)) return 0;
        snprintf(out, cap, "%s", prog);
        return 1;
    }
    const char *path = getenv("PATH");
    if (!path) path = "/usr/local/bin:/usr/bin:/bin";
    while (*path) {
        const char *end = strchr(path, ':');
        size_t len = end ? (size_t)(end - path) : strlen(path);
        if (len && len + 1 + strlen(prog) < cap) {
            snprintf(out, cap, "%.*s/%s", (int)len, path, prog);
            if (!access(out, X_OK)) return 1;
        }
        path += len + (end ? 1 : 0);
    }
    return 0;
}

static int is_wsl(void)
{
    struct stat st;
    return stat("/proc/sys/fs/binfmt_misc/WSLInterop", &st) == 0 || getenv("WSL_DISTRO_NAME") != NULL;
}

static uint32_t open_url(const char *url)
{
    char exe[4096];
    const char *b = getenv("WB_BROWSER");
    if (b && *b) {
        if (!find_exe(b, exe, sizeof exe)) return ERROR_FILE_NOT_FOUND_;
    } else if (!find_exe("xdg-open", exe, sizeof exe) && !find_exe("wslview", exe, sizeof exe) &&
               !(is_wsl() && find_exe("/mnt/c/Windows/explorer.exe", exe, sizeof exe)))
        return ERROR_NO_ASSOCIATION_;

    pid_t pid = fork();
    if (pid < 0) return ERROR_ACCESS_DENIED_;
    if (pid == 0) {
        setsid();
        if (fork() != 0) _exit(0);
        close_range(3, ~0U, 0);
        char *argv[] = { exe, (char *)url, NULL };
        execv(exe, argv);
        _exit(127);
    }
    int status;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    return 0;
}

NTSTATUS wb_shell_call(ULONG func, void *params)
{
    if (func != WB_SHELL_OPEN_URL || !params) return STATUS_INVALID_PARAMETER;
    wb_shell_url *p = params;
    if (!p->url || !p->len || p->len > WB_SHELL_URL_MAX) return STATUS_INVALID_PARAMETER;
    char *u = malloc(p->len + 1);
    if (!u) return STATUS_NO_MEMORY;
    memcpy(u, (const void *)(uintptr_t)p->url, p->len);
    u[p->len] = 0;
    p->error = url_ok(u, p->len) ? open_url(u) : ERROR_NO_ASSOCIATION_;
    if (getenv("WB_DEBUG")) fprintf(stderr, "winbridge: open URL in the host browser (%u)\n", p->error);
    free(u);
    return STATUS_SUCCESS;
}
