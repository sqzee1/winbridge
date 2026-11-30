/* child.c - helper program for the process tests (normal mingw CRT).
 *   child args A B ...   print argc and the arguments
 *   child exit N         exit with N (decimal or 0x hex, full 32 bits)
 *   child upper          copy stdin to stdout in upper case
 *   child env NAME       print the variable or (unset)
 *   child cwd            print the current directory
 *   child pid            print the process id
 *   child sleep          sleep 30 s (to be terminated)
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
    } else {
        return 2;
    }
    return 0;
}
