/* proc.c - system, _popen/_pclose, _spawnv family (through cmd.exe and
 * CreateProcess, as msvcrt does).
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "crt.h"

typedef struct { HANDLE hProcess, hThread; DWORD dwProcessId, dwThreadId; } proc_info;
typedef struct {
    DWORD cb; LPSTR r, desk, title; DWORD x, y, xs, ys, xc, yc, fill, flags; WORD show, cbr2; BYTE *r2;
    HANDLE in, out, err;
} startup_a;

__declspec(dllimport) BOOL  CreateProcessA(LPCSTR, LPSTR, LPVOID, LPVOID, BOOL, DWORD, LPVOID, LPCSTR, LPVOID, proc_info *);
__declspec(dllimport) DWORD WaitForSingleObject(HANDLE, DWORD);
__declspec(dllimport) BOOL  GetExitCodeProcess(HANDLE, LPDWORD);
__declspec(dllimport) BOOL  CreatePipe(PHANDLE, PHANDLE, LPVOID, DWORD);
__declspec(dllimport) DWORD GetEnvironmentVariableA(LPCSTR, LPSTR, DWORD);

int _open_osfhandle(intptr_t h, int flags);
FILE *_fdopen(int fd, const char *mode);
int fclose(FILE *f);
int fflush(FILE *f);
int _fileno(FILE *f);

static void comspec(char *out, size_t cap)
{
    if (!GetEnvironmentVariableA("ComSpec", out, (DWORD)cap)) strcpy(out, "C:\\windows\\system32\\cmd.exe");
}

static int spawn(const char *app, char *line, HANDLE in, HANDLE out, int wait, HANDLE *proc)
{
    startup_a si;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.flags = 0x100;                                 /* STARTF_USESTDHANDLES */
    si.in = in ? in : crt_fd_handle(0);
    si.out = out ? out : crt_fd_handle(1);
    si.err = crt_fd_handle(2);
    proc_info pi;
    crt_flush_all();                                  /* the child writes to the same streams */
    if (!CreateProcessA(app, line, NULL, NULL, 1, 0, NULL, NULL, &si, &pi)) { crt_dosmaperr(GetLastError()); return -1; }
    CloseHandle(pi.hThread);
    if (!wait) { *proc = pi.hProcess; return 0; }
    DWORD code = 0;
    WaitForSingleObject(pi.hProcess, 0xFFFFFFFFu);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    return (int)code;
}

CRT int system(const char *cmd)
{
    char cs[260];
    comspec(cs, sizeof cs);
    if (!cmd) return GetFileAttributesA(cs) != 0xFFFFFFFFu;   /* is a command processor available? */
    size_t n = strlen(cmd) + 16;
    char *line = malloc(n);
    if (!line) return -1;
    strcpy(line, "cmd.exe /c ");
    strcat(line, cmd);
    int r = spawn(cs, line, NULL, NULL, 1, NULL);
    free(line);
    return r;
}

/* _popen: one child per stream, remembered for _pclose */
static struct { FILE *f; HANDLE proc; } popens[16];

CRT FILE *_popen(const char *cmd, const char *mode)
{
    int reading = mode[0] == 'r';
    HANDLE rd, wr;
    if (!CreatePipe(&rd, &wr, NULL, 0)) { crt_dosmaperr(GetLastError()); return NULL; }
    char cs[260];
    comspec(cs, sizeof cs);
    char *line = malloc(strlen(cmd) + 16);
    strcpy(line, "cmd.exe /c ");
    strcat(line, cmd);
    HANDLE proc = NULL;
    int r = spawn(cs, line, reading ? NULL : rd, reading ? wr : NULL, 0, &proc);
    free(line);
    CloseHandle(reading ? wr : rd);                   /* keep only our end */
    if (r < 0) { CloseHandle(reading ? rd : wr); return NULL; }
    int fd = _open_osfhandle((intptr_t)(reading ? rd : wr), strchr(mode, 'b') ? 0x8000 : 0x4000);
    FILE *f = fd >= 0 ? _fdopen(fd, reading ? "r" : "w") : NULL;
    for (int i = 0; i < 16 && f; i++) if (!popens[i].f) { popens[i].f = f; popens[i].proc = proc; break; }
    return f;
}

CRT int _pclose(FILE *f)
{
    for (int i = 0; i < 16; i++) {
        if (popens[i].f != f) continue;
        fclose(f);
        DWORD code = 0;
        WaitForSingleObject(popens[i].proc, 0xFFFFFFFFu);
        GetExitCodeProcess(popens[i].proc, &code);
        CloseHandle(popens[i].proc);
        popens[i].f = NULL;
        return (int)code;
    }
    crt_set_errno(EINVAL);
    return -1;
}

/* _spawnv(mode, path, argv): P_WAIT 0 returns the exit code, P_NOWAIT 1 the process handle */
static intptr_t spawnv_impl(int mode, const char *path, const char *const *argv, int search)
{
    size_t n = 0;
    for (int i = 0; argv[i]; i++) n += strlen(argv[i]) + 3;
    char *line = malloc(n + 1);
    if (!line) return -1;
    line[0] = 0;
    for (int i = 0; argv[i]; i++) {
        if (i) strcat(line, " ");
        int q = !argv[i][0] || strchr(argv[i], ' ') || strchr(argv[i], '\t');
        if (q) strcat(line, "\"");
        strcat(line, argv[i]);
        if (q) strcat(line, "\"");
    }
    HANDLE proc = NULL;
    int r = spawn(search ? NULL : path, line, NULL, NULL, mode == 0, &proc);
    free(line);
    if (r < 0) return -1;
    return mode == 0 ? r : (intptr_t)proc;
}

CRT intptr_t _spawnv(int mode, const char *path, const char *const *argv)  { return spawnv_impl(mode, path, argv, 0); }
CRT intptr_t _spawnvp(int mode, const char *file, const char *const *argv) { (void)file; return spawnv_impl(mode, file, argv, 1); }
