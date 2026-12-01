/* inherit.c - phase 9b: handle inheritance. The parent marks handles
 * inheritable (SECURITY_ATTRIBUTES, SetHandleInformation, DuplicateHandle)
 * and runs itself as the child, which uses them at the same values: an
 * unnamed event, a semaphore, an anonymous pipe, a named pipe instance and
 * a handle to the parent process. A second child gets only the handles of
 * PROC_THREAD_ATTRIBUTE_HANDLE_LIST. Output must match
 * tests/expected/inherit.out.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "testlib.h"

TESTLIB_CRT

#define NH 6
enum { EV, SEM, WR, PIPE, PRC, PID };

static void put_hex(WCHAR *d, unsigned long long v)
{
    WCHAR tmp[20];
    int n = 0;
    do { int x = (int)(v & 15); tmp[n++] = (WCHAR)(x < 10 ? '0' + x : 'a' + x - 10); v >>= 4; } while (v);
    while (n) *d++ = tmp[--n];
    *d = 0;
}

static const WCHAR *get_hex(const WCHAR *s, unsigned long long *v)
{
    while (*s == ' ') s++;
    *v = 0;
    for (;; s++) {
        if (*s >= '0' && *s <= '9') *v = *v * 16 + (unsigned)(*s - '0');
        else if (*s >= 'a' && *s <= 'f') *v = *v * 16 + (unsigned)(*s - 'a' + 10);
        else break;
    }
    return s;
}

/* ---------------- child ---------------- */

static int child(const WCHAR *args, int limited)
{
    unsigned long long v[NH];
    for (int i = 0; i < NH; i++) args = get_hex(args, &v[i]);
    HANDLE ev = (HANDLE)v[EV], sem = (HANDLE)v[SEM], wr = (HANDLE)v[WR], np = (HANDLE)v[PIPE], proc = (HANDLE)v[PRC];

    if (limited) {
        DWORD f = 0;
        t_check(GetHandleInformation(wr, &f) && f == HANDLE_FLAG_INHERIT, "child 2: the listed pipe end is there", f);
        DWORD w;
        t_check(WriteFile(wr, "two", 3, &w, NULL) && w == 3, "child 2: writes to it", GetLastError());
        t_check(WaitForSingleObject(ev, 0) == WAIT_FAILED || !GetHandleInformation(ev, &f) || f == 0,
                "child 2: the event was not listed", 0);
        return 9;
    }

    DWORD f = 0;
    t_check(GetHandleInformation(ev, &f), "child: the event handle is valid", GetLastError());
    t_check(f == HANDLE_FLAG_INHERIT, "child: and still inheritable", f);
    t_check(WaitForSingleObject(ev, 0) == WAIT_TIMEOUT, "child: the event is not signaled yet", 0);
    t_check(SetEvent(ev), "child: SetEvent", GetLastError());

    t_check(ReleaseSemaphore(sem, 2, NULL), "child: ReleaseSemaphore by 2", GetLastError());

    DWORD w;
    t_check(WriteFile(wr, "hello", 5, &w, NULL) && w == 5, "child: writes into the inherited pipe", GetLastError());
    CloseHandle(wr);

    union { FILE_NAME_INFO fni; char b[256]; } u;
    BOOL ok = GetFileInformationByHandleEx(np, FileNameInfo, &u, sizeof u);
    static const WCHAR want[] = L"\\WbInherit";
    int same = ok && u.fni.FileNameLength == sizeof want - 2;
    for (int i = 0; same && want[i]; i++) same = u.fni.FileName[i] == want[i];
    t_check(same, "child: the named pipe instance knows its name", GetLastError());

    t_check(WaitForSingleObject(proc, 0) == WAIT_TIMEOUT, "child: the parent process is alive", 0);
    t_check(GetProcessId(proc) == (DWORD)v[PID], "child: GetProcessId of the parent handle", GetProcessId(proc));
    return 7;
}

/* ---------------- parent ---------------- */

static WCHAR self[300];

static BOOL spawn(const WCHAR *mode, const HANDLE *h, LPPROC_THREAD_ATTRIBUTE_LIST al, PROCESS_INFORMATION *pi)
{
    WCHAR line[800];
    lstrcpyW(line, L"\"");
    lstrcatW(line, self);
    lstrcatW(line, L"\" ");
    lstrcatW(line, mode);
    for (int i = 0; i < NH; i++) {
        WCHAR x[24];
        lstrcatW(line, L" ");
        put_hex(x, (unsigned long long)(ULONG_PTR)h[i]);
        lstrcatW(line, x);
    }
    STARTUPINFOEXW si;
    memset(&si, 0, sizeof si);
    si.StartupInfo.cb = al ? sizeof si : sizeof si.StartupInfo;
    si.lpAttributeList = al;
    return CreateProcessW(NULL, line, NULL, NULL, TRUE, al ? EXTENDED_STARTUPINFO_PRESENT : 0, NULL, NULL,
                          &si.StartupInfo, pi);
}

static void parent(void)
{
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    HANDLE h[NH];
    h[EV] = CreateEventW(&sa, TRUE, FALSE, NULL);
    t_check(h[EV] != NULL, "inheritable unnamed event", GetLastError());
    DWORD f = 0;
    t_check(GetHandleInformation(h[EV], &f) && f == HANDLE_FLAG_INHERIT, "GetHandleInformation: HANDLE_FLAG_INHERIT", f);

    h[SEM] = CreateSemaphoreW(NULL, 0, 5, NULL);
    t_check(GetHandleInformation(h[SEM], &f) && f == 0, "a semaphore without SECURITY_ATTRIBUTES is not", f);
    t_check(SetHandleInformation(h[SEM], HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT), "SetHandleInformation", GetLastError());
    t_check(GetHandleInformation(h[SEM], &f) && f == HANDLE_FLAG_INHERIT, "now it is", f);

    HANDLE rd;
    t_check(CreatePipe(&rd, &h[WR], &sa, 0), "CreatePipe with inheritable ends", GetLastError());
    t_check(SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0), "the read end stays here", GetLastError());

    h[PIPE] = CreateNamedPipeW(L"\\\\.\\pipe\\WbInherit", PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE, 4, 512, 512, 0, &sa);
    t_check(h[PIPE] != INVALID_HANDLE_VALUE, "inheritable named pipe instance", GetLastError());

    t_check(DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(), &h[PRC], 0, TRUE,
                            DUPLICATE_SAME_ACCESS), "DuplicateHandle of the process, inheritable", GetLastError());
    h[PID] = (HANDLE)(ULONG_PTR)GetCurrentProcessId();

    HANDLE prot = CreateEventW(NULL, FALSE, FALSE, NULL);
    SetHandleInformation(prot, HANDLE_FLAG_PROTECT_FROM_CLOSE, HANDLE_FLAG_PROTECT_FROM_CLOSE);
    t_check(GetHandleInformation(prot, &f) && f == HANDLE_FLAG_PROTECT_FROM_CLOSE, "HANDLE_FLAG_PROTECT_FROM_CLOSE", f);
    t_check(!CloseHandle(prot), "CloseHandle of a protected handle fails", 0);
    SetHandleInformation(prot, HANDLE_FLAG_PROTECT_FROM_CLOSE, 0);
    t_check(CloseHandle(prot), "and works once the flag is cleared", GetLastError());

    PROCESS_INFORMATION pi;
    t_check(spawn(L"child", h, NULL, &pi), "CreateProcess with bInheritHandles", GetLastError());
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    t_check(code == 7, "child exit code", code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);

    t_check(WaitForSingleObject(h[EV], 0) == WAIT_OBJECT_0, "the child's SetEvent is seen here", 0);
    t_check(WaitForSingleObject(h[SEM], 0) == WAIT_OBJECT_0 && WaitForSingleObject(h[SEM], 0) == WAIT_OBJECT_0 &&
            WaitForSingleObject(h[SEM], 0) == WAIT_TIMEOUT, "the semaphore count is 2", 0);
    char buf[16];
    DWORD n = 0;
    t_check(ReadFile(rd, buf, 5, &n, NULL) && n == 5 && buf[0] == 'h' && buf[4] == 'o', "the child's bytes arrive", n);

    /* only the listed handle */
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(NULL, 1, 0, &size);
    t_check(size > 0 && GetLastError() == ERROR_INSUFFICIENT_BUFFER, "InitializeProcThreadAttributeList size query", GetLastError());
    LPPROC_THREAD_ATTRIBUTE_LIST al = HeapAlloc(GetProcessHeap(), 0, size);
    t_check(InitializeProcThreadAttributeList(al, 1, 0, &size), "InitializeProcThreadAttributeList", GetLastError());
    t_check(UpdateProcThreadAttribute(al, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &h[WR], sizeof(HANDLE), NULL, NULL),
            "UpdateProcThreadAttribute(HANDLE_LIST)", GetLastError());
    t_check(spawn(L"limited", h, al, &pi), "CreateProcess with a handle list", GetLastError());
    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &code);
    t_check(code == 9, "second child exit code", code);
    DeleteProcThreadAttributeList(al);
    t_check(ReadFile(rd, buf, 3, &n, NULL) && n == 3 && buf[0] == 't', "its bytes arrive", n);
}

void start(void)
{
    GetModuleFileNameW(NULL, self, 300);
    const WCHAR *cl = GetCommandLineW();
    if (*cl == '"') { cl++; while (*cl && *cl != '"') cl++; if (*cl) cl++; }
    else while (*cl && *cl != ' ') cl++;
    while (*cl == ' ') cl++;
    if (cl[0] == 'c' && cl[1] == 'h' && cl[2] == 'i') ExitProcess(child(cl + 5, 0));
    if (cl[0] == 'l' && cl[1] == 'i' && cl[2] == 'm') ExitProcess(child(cl + 7, 1));
    parent();
    t_out(t_failures ? "inherit: FAILED\n" : "inherit: all passed\n");
    ExitProcess(t_failures != 0);
}
