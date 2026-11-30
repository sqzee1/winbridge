/* proc_basic.c - phase 5c: CreateProcess, exit codes, pipes, environment,
 * current directory, suspension, termination (kernel32, no CRT).
 * Uses child.exe from the same directory. Output must match
 * tests/expected/proc_basic.out.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "testlib.h"

TESTLIB_CRT

static WCHAR child[300];

static int t_streq(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }
static int t_ends(const char *s, const char *tail)
{
    size_t n = t_strlen(s), m = t_strlen(tail);
    return n >= m && t_streq(s + n - m, tail);
}

/* run child with `args`, optional std handles; returns process info */
static BOOL run(const WCHAR *args, HANDLE in, HANDLE out, DWORD flags, LPVOID env, LPCWSTR cwd, PROCESS_INFORMATION *pi)
{
    WCHAR line[600];
    lstrcpyW(line, L"\"");
    lstrcatW(line, child);
    lstrcatW(line, L"\" ");
    lstrcatW(line, args);
    STARTUPINFOW si;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    if (in || out) {
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = in ? in : GetStdHandle(STD_INPUT_HANDLE);
        si.hStdOutput = out ? out : GetStdHandle(STD_OUTPUT_HANDLE);
        si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    }
    return CreateProcessW(NULL, line, NULL, NULL, TRUE, flags, env, cwd, &si, pi);
}

static DWORD wait_code(PROCESS_INFORMATION *pi)
{
    DWORD code = 0xDEAD;
    WaitForSingleObject(pi->hProcess, 10000);
    GetExitCodeProcess(pi->hProcess, &code);
    CloseHandle(pi->hProcess);
    CloseHandle(pi->hThread);
    return code;
}

/* run child with stdout on a pipe, return what it printed (without the newline) */
static void capture(const WCHAR *args, LPVOID env, LPCWSTR cwd, DWORD flags, char *out, DWORD cap)
{
    HANDLE r, w;
    CreatePipe(&r, &w, NULL, 0);
    PROCESS_INFORMATION pi;
    DWORD total = 0, got;
    out[0] = 0;
    if (!run(args, NULL, w, flags, env, cwd, &pi)) { CloseHandle(r); CloseHandle(w); return; }
    CloseHandle(w);                                   /* only the child holds the write end now */
    while (total < cap - 1 && ReadFile(r, out + total, cap - 1 - total, &got, NULL) && got) total += got;
    out[total] = 0;
    while (total && (out[total - 1] == '\n' || out[total - 1] == '\r')) out[--total] = 0;
    CloseHandle(r);
    wait_code(&pi);
}

int start(void)
{
    t_out("proc_basic: processes and pipes\n");
    DWORD n = GetModuleFileNameW(NULL, child, 300);
    while (n && child[n - 1] != '\\') n--;
    child[n] = 0;
    lstrcatW(child, L"child.exe");

    PROCESS_INFORMATION pi;
    t_check(run(L"exit 42", NULL, NULL, 0, NULL, NULL, &pi) && pi.dwProcessId != 0, "CreateProcess", GetLastError());
    DWORD pid = pi.dwProcessId;
    t_check(GetProcessId(pi.hProcess) == pid, "GetProcessId matches PROCESS_INFORMATION", 0);
    t_check(wait_code(&pi) == 42, "exit code 42", 0);

    run(L"exit 0xC0000005", NULL, NULL, 0, NULL, NULL, &pi);
    DWORD c = wait_code(&pi);
    t_check(c == 0xC0000005, "full 32-bit exit code (0xC0000005)", c);

    char out[256];
    capture(L"args one \"two words\" three", NULL, NULL, 0, out, sizeof out);
    t_out("  child said: "); t_out(out); t_out("\n");
    t_check(t_streq(out, "argc=4 [one] [two words] [three]"), "arguments with quotes reach argv", 0);

    HANDLE r1, w1, r2, w2;
    CreatePipe(&r1, &w1, NULL, 0);
    CreatePipe(&r2, &w2, NULL, 0);
    BOOL ok = run(L"upper", r1, w2, 0, NULL, NULL, &pi);
    CloseHandle(r1);
    CloseHandle(w2);
    DWORD w = 0, got = 0;
    WriteFile(w1, "hello, pipe", 11, &w, NULL);
    CloseHandle(w1);                                  /* end of input for the child */
    char up[64];
    DWORD total = 0;
    while (ReadFile(r2, up + total, sizeof up - 1 - total, &got, NULL) && got) total += got;
    up[total] = 0;
    DWORD last = GetLastError();
    CloseHandle(r2);
    t_check(ok && t_streq(up, "HELLO, PIPE"), "stdin and stdout pipes (child upper-cases)", total);
    t_check(last == ERROR_BROKEN_PIPE, "reading a pipe whose writer exited -> ERROR_BROKEN_PIPE", last);
    wait_code(&pi);

    SetEnvironmentVariableA("WB_INHERIT", "yes");
    capture(L"env WB_INHERIT", NULL, NULL, 0, out, sizeof out);
    t_check(t_streq(out, "yes"), "environment is inherited", 0);
    static WCHAR env[] = L"WB_X=from-parent\0SystemRoot=C:\\windows\0";
    capture(L"env WB_X", env, NULL, CREATE_UNICODE_ENVIRONMENT, out, sizeof out);
    t_check(t_streq(out, "from-parent"), "explicit environment block", 0);
    capture(L"env WB_INHERIT", env, NULL, CREATE_UNICODE_ENVIRONMENT, out, sizeof out);
    t_check(t_streq(out, "(unset)"), "explicit block replaces the inherited one", 0);

    WCHAR dir[300];
    GetTempPathW(300, dir);
    lstrcatW(dir, L"proc_cwd");
    CreateDirectoryW(dir, NULL);
    capture(L"cwd", NULL, dir, 0, out, sizeof out);
    t_check(t_ends(out, "\\proc_cwd"), "lpCurrentDirectory", 0);
    RemoveDirectoryW(dir);

    capture(L"pid", NULL, NULL, 0, out, sizeof out);
    DWORD cpid = 0;
    for (char *p = out; *p >= '0' && *p <= '9'; p++) cpid = cpid * 10 + (DWORD)(*p - '0');
    t_check(cpid != 0 && cpid != GetCurrentProcessId(), "child has its own process id", cpid);

    run(L"sleep", NULL, NULL, 0, NULL, NULL, &pi);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    t_check(code == STILL_ACTIVE && WaitForSingleObject(pi.hProcess, 0) == WAIT_TIMEOUT, "running child: STILL_ACTIVE", code);
    t_check(TerminateProcess(pi.hProcess, 99), "TerminateProcess", 0);
    t_check(WaitForSingleObject(pi.hThread, 5000) == WAIT_OBJECT_0, "main thread handle signals at exit", 0);
    t_check(wait_code(&pi) == 99, "terminated child exits with the given code", 0);

    run(L"exit 5", NULL, NULL, CREATE_SUSPENDED, NULL, NULL, &pi);
    t_check(WaitForSingleObject(pi.hProcess, 300) == WAIT_TIMEOUT, "CREATE_SUSPENDED child does not run", 0);
    t_check(ResumeThread(pi.hThread) == 1, "ResumeThread", 0);
    t_check(wait_code(&pi) == 5, "resumed child runs to completion", 0);

    STARTUPINFOW si;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    WCHAR bad[] = L"no_such_program.exe";
    t_check(!CreateProcessW(NULL, bad, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi) && GetLastError() == ERROR_FILE_NOT_FOUND,
            "missing program -> ERROR_FILE_NOT_FOUND", GetLastError());

    HANDLE pr, pw, dup;
    CreatePipe(&pr, &pw, NULL, 0);
    t_check(DuplicateHandle(GetCurrentProcess(), pw, GetCurrentProcess(), &dup, 0, FALSE, DUPLICATE_SAME_ACCESS | DUPLICATE_CLOSE_SOURCE),
            "DuplicateHandle (close source)", 0);
    WriteFile(dup, "x", 1, &w, NULL);
    CloseHandle(dup);
    got = 0;
    ReadFile(pr, up, 4, &got, NULL);
    t_check(got == 1 && up[0] == 'x', "duplicate handle writes into the same pipe", got);
    CloseHandle(pr);

    t_out(t_failures ? "proc_basic: FAILED\n" : "proc_basic: all checks passed\n");
    ExitProcess((UINT)t_failures);
}
