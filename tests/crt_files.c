/* crt_files.c - phase 5a: an ordinary C program using files, directories,
 * the environment and time through msvcrt.dll (normal mingw-w64 CRT).
 * Output must match tests/expected/crt_files.out.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define __USE_MINGW_ANSI_STDIO 0
#include <direct.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

static int failures;
static void check(int ok, const char *what)
{
    printf("%s  %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failures++;
}

int main(void)
{
    printf("crt_files: files through msvcrt\n");

    const char *tmp = getenv("TEMP");
    check(tmp && strstr(tmp, "\\AppData\\Local\\Temp") != NULL, "getenv(TEMP)");
    check(getenv("temp") == tmp, "getenv is case-insensitive");
    check(getenv("NO_SUCH_VARIABLE") == NULL, "getenv of a missing variable is NULL");
    _putenv("WB_CRT=yes");
    check(getenv("WB_CRT") && strcmp(getenv("WB_CRT"), "yes") == 0, "_putenv then getenv");

    char dir[300];
    snprintf(dir, sizeof dir, "%s\\wbtest_crt", tmp);
    _rmdir(dir);
    check(_mkdir(dir) == 0 && _chdir(dir) == 0, "_mkdir + _chdir");
    char cwd[300];
    check(_getcwd(cwd, sizeof cwd) && strstr(cwd, "wbtest_crt"), "_getcwd");

    FILE *f = fopen("data.txt", "w");
    check(f != NULL, "fopen(w)");
    fprintf(f, "line one\nline two\n%d %s %.2f\n", 42, "end", 3.5);
    check(fclose(f) == 0, "fclose");

    struct stat st;
    check(stat("data.txt", &st) == 0 && (st.st_mode & S_IFREG), "stat: regular file");
    /* text mode: 3 newlines became CRLF on disk */
    check(st.st_size == (long)strlen("line one\nline two\n42 end 3.50\n") + 3, "text mode writes CRLF (size)");

    f = fopen("DATA.TXT", "r");
    char line[64];
    check(f && fgets(line, sizeof line, f) && strcmp(line, "line one\n") == 0, "fopen(r) another case + fgets (CRLF -> LF)");
    fgets(line, sizeof line, f);
    fgets(line, sizeof line, f);
    check(strcmp(line, "42 end 3.50\n") == 0, "third line");
    check(fgets(line, sizeof line, f) == NULL && feof(f), "end of file");
    fclose(f);

    f = fopen("bin.dat", "wb+");
    unsigned char bytes[300];
    for (int i = 0; i < 300; i++) bytes[i] = (unsigned char)i;
    fwrite(bytes, 1, 300, f);
    fseek(f, 10, SEEK_SET);
    check(fgetc(f) == 10 && ftell(f) == 11, "binary fseek/fgetc/ftell");
    fseek(f, -1, SEEK_END);
    check(fgetc(f) == (299 & 0xFF), "fseek SEEK_END");
    fseek(f, 0, SEEK_END);
    check(ftell(f) == 300, "binary size 300 (no translation)");
    fclose(f);

    f = fopen("data.txt", "a");
    fputs("appended\n", f);
    fclose(f);
    stat("data.txt", &st);
    check(st.st_size == (long)strlen("line one\nline two\n42 end 3.50\nappended\n") + 4, "fopen(a) appends");

    check(rename("bin.dat", "renamed.dat") == 0 && _access("renamed.dat", 0) == 0 && _access("bin.dat", 0) == -1,
          "rename + _access");
    check(rename("data.txt", "renamed.dat") == -1, "rename onto an existing file fails");

    struct _finddata_t fd;
    intptr_t h = _findfirst("*.*", &fd);
    int count = 0;
    char names[200] = "";
    if (h != -1) {
        do {
            if (strcmp(fd.name, ".") && strcmp(fd.name, "..")) { strcat(names, " "); strcat(names, fd.name); count++; }
        } while (_findnext(h, &fd) == 0);
        _findclose(h);
    }
    printf("  _findfirst:%s\n", names);
    check(count == 2, "_findfirst lists 2 files");

    check(remove("renamed.dat") == 0 && remove("data.txt") == 0 && remove("data.txt") == -1, "remove");
    check(fopen("missing.txt", "r") == NULL, "fopen of a missing file fails");
    _chdir("..");
    check(_rmdir(dir) == 0, "_rmdir");

    time_t now = time(NULL);
    check(now > 1700000000, "time() is current");
    time_t fixed = 1700000000;
    char tbuf[64];
    strftime(tbuf, sizeof tbuf, "%Y-%m-%d %H:%M:%S %a %b %j", gmtime(&fixed));
    printf("  strftime(gmtime(1700000000)) = %s\n", tbuf);
    check(strcmp(tbuf, "2023-11-14 22:13:20 Tue Nov 318") == 0, "gmtime + strftime");
    struct tm t = { 0, 0, 12, 29, 1, 124, 0, 0, 0 };   /* 2024-02-29 12:00 local */
    time_t mk = mktime(&t);
    struct tm *back = localtime(&mk);
    check(back && back->tm_mday == 29 && back->tm_mon == 1 && back->tm_hour == 12 && back->tm_wday == 4,
          "mktime/localtime round trip (2024-02-29 is a Thursday)");

    printf(failures ? "crt_files: FAILED\n" : "crt_files: all checks passed\n");
    return failures;
}
