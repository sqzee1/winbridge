/* child.c - helper program for the process tests (normal mingw CRT).
 *   child args A B ...   print argc and the arguments
 *   child exit N         exit with N (decimal or 0x hex, full 32 bits)
 *   child upper          copy stdin to stdout in upper case
 *   child env NAME       print the variable or (unset)
 *   child cwd            print the current directory
 *   child pid            print the process id
 *   child sleep          sleep 30 s (to be terminated)
 *   child ipc            the other side of ipc_basic (named objects)
 *   child pipe / reg     the other side of pipe_basic (named pipe, shared registry)
 * stdout/stdin are binary so pipe tests see exact bytes.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define __USE_MINGW_ANSI_STDIO 0
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

int main(int argc, char **argv)
{
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stdin), _O_BINARY);
    if (argc < 2) return 2;
    const char *m = argv[1];
    if (!strcmp(m, "args")) {
        printf("argc=%d", argc - 1);
        for (int i = 2; i < argc; i++) printf(" [%s]", argv[i]);
        printf("\n");
    } else if (!strcmp(m, "exit") && argc > 2) {
        fflush(stdout);
        ExitProcess((UINT)strtoul(argv[2], NULL, 0));
    } else if (!strcmp(m, "upper")) {
        int c;
        while ((c = getchar()) != EOF) putchar(c >= 'a' && c <= 'z' ? c - 32 : c);
    } else if (!strcmp(m, "env") && argc > 2) {
        const char *v = getenv(argv[2]);
        printf("%s\n", v ? v : "(unset)");
    } else if (!strcmp(m, "cwd")) {
        char buf[300];
        printf("%s\n", _getcwd(buf, sizeof buf) ? buf : "?");
    } else if (!strcmp(m, "pid")) {
        printf("%lu\n", GetCurrentProcessId());
    } else if (!strcmp(m, "system")) {             /* msvcrt system() -> cmd.exe /c */
        fflush(stdout);
        int r = system("echo via system& exit /b 4");
        printf("system returned %d\n", r);
    } else if (!strcmp(m, "popen")) {              /* msvcrt _popen() reading a cmd.exe pipe */
        FILE *p = _popen("echo via popen", "r");
        char line[128] = "";
        if (p && fgets(line, sizeof line, p)) line[strcspn(line, "\r\n")] = 0;
        int r = p ? _pclose(p) : -1;
        printf("popen read [%s] status %d\n", line, r);
    } else if (!strcmp(m, "sleep")) {
        Sleep(30000);
    } else if (!strcmp(m, "ipc")) {                /* ipc_basic: named objects of the parent */
        HANDLE go = OpenEventW(SYNCHRONIZE, FALSE, L"WbIpcGo");
        HANDLE done = OpenEventW(EVENT_MODIFY_STATE, FALSE, L"WbIpcDone");
        HANDLE map = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, L"WbIpcMap");
        HANDLE mtx = OpenMutexW(SYNCHRONIZE, FALSE, L"WbIpcMutex");
        HANDLE sem = OpenSemaphoreW(SEMAPHORE_MODIFY_STATE, FALSE, L"Local\\WbIpcSem");
        if (!go || !done || !map || !mtx || !sem) return 3;
        char *p = MapViewOfFile(map, FILE_MAP_WRITE, 0, 0, 0);
        if (!p) return 4;
        if (WaitForSingleObject(go, 10000) != WAIT_OBJECT_0) return 5;
        strcpy(p + 256, "child saw: ");
        strcat(p + 256, p);
        if (WaitForSingleObject(mtx, 10000) != WAIT_OBJECT_0) return 6;   /* never released */
        if (!ReleaseSemaphore(sem, 2, NULL)) return 7;
        SetEvent(done);
    } else if (!strcmp(m, "pipe")) {               /* pipe_basic: client of \\.\pipe\WbTestMsg */
        const wchar_t *name = L"\\\\.\\pipe\\WbTestMsg";
        HANDLE h = INVALID_HANDLE_VALUE;
        for (int i = 0; i < 100 && h == INVALID_HANDLE_VALUE; i++) {
            if (!WaitNamedPipeW(name, 5000)) return 3;
            h = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
        }
        if (h == INVALID_HANDLE_VALUE) return 4;
        DWORD mode = PIPE_READMODE_MESSAGE, w, got = 0;
        char buf[16];
        if (!SetNamedPipeHandleState(h, &mode, NULL, NULL)) return 5;
        if (!TransactNamedPipe(h, "ping from child", 15, buf, sizeof buf, &got, NULL)) return 6;
        (void)w;
        if (got != 4 || memcmp(buf, "pong", 4)) return 7;
        CloseHandle(h);
    } else if (!strcmp(m, "reg")) {                /* pipe_basic: the registry is shared */
        HKEY k;
        DWORD v = 0, size = sizeof v;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\WinBridgeTest\\Shared", 0, KEY_ALL_ACCESS, &k)) return 3;
        if (RegQueryValueExW(k, L"FromParent", NULL, NULL, (BYTE *)&v, &size) || v != 7) return 4;
        v = 42;
        if (RegSetValueExW(k, L"FromChild", 0, REG_DWORD, (const BYTE *)&v, sizeof v)) return 5;
        RegCloseKey(k);
    } else {
        return 2;
    }
    return 0;
}
