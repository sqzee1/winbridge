/* pipe_basic.c - phase 6b: named pipes (byte and message, in one process
 * and across processes) and the registry shared by every process through
 * the wbserver. Uses child.exe ("pipe" and "reg" modes) from the same
 * directory. Output must match tests/expected/pipe_basic.out.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "testlib.h"

TESTLIB_CRT

static WCHAR child[300];

static int t_memeq(const char *a, const char *b, DWORD n) { while (n--) if (*a++ != *b++) return 0; return 1; }

static DWORD run_child(const WCHAR *args, PROCESS_INFORMATION *pi)
{
    WCHAR line[600];
    lstrcpyW(line, L"\"");
    lstrcatW(line, child);
    lstrcatW(line, L"\" ");
    lstrcatW(line, args);
    STARTUPINFOW si;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    return CreateProcessW(NULL, line, NULL, NULL, FALSE, 0, NULL, NULL, &si, pi);
}

static DWORD wait_child(PROCESS_INFORMATION *pi)
{
    DWORD code = 0xDEAD;
    WaitForSingleObject(pi->hProcess, 15000);
    GetExitCodeProcess(pi->hProcess, &code);
    CloseHandle(pi->hProcess);
    CloseHandle(pi->hThread);
    return code;
}

#define MSG_PIPE  L"\\\\.\\pipe\\WbTestMsg"
#define BYTE_PIPE L"\\\\.\\pipe\\WbTestByte"

static void registry(void)
{
    HKEY k;
    DWORD disp = 0;
    LONG r = RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\WinBridgeTest\\Shared", 0, NULL, 0, KEY_ALL_ACCESS, NULL, &k, &disp);
    t_check(r == ERROR_SUCCESS, "RegCreateKeyEx", (unsigned long long)r);
    DWORD v = 7;
    RegSetValueExW(k, L"FromParent", 0, REG_DWORD, (const BYTE *)&v, sizeof v);
    RegDeleteValueW(k, L"FromChild");

    PROCESS_INFORMATION pi;
    t_check(run_child(L"reg", &pi), "start the registry child", GetLastError());
    DWORD code = wait_child(&pi);
    t_check(code == 0, "the child read the parent's value (no flush needed)", code);

    DWORD got = 0, size = sizeof got, type = 0;
    r = RegQueryValueExW(k, L"FromChild", NULL, &type, (BYTE *)&got, &size);
    t_check(r == ERROR_SUCCESS && type == REG_DWORD && got == 42, "the parent sees the child's value", got);
    RegCloseKey(k);
    RegDeleteKeyW(HKEY_CURRENT_USER, L"Software\\WinBridgeTest\\Shared");
}

int start(void)
{
    t_out("pipe_basic: named pipes and the shared registry\n");
    DWORD n = GetModuleFileNameW(NULL, child, 300);
    while (n && child[n - 1] != '\\') n--;
    child[n] = 0;
    lstrcatW(child, L"child.exe");

    registry();

    /* ---- creation and names ---- */
    HANDLE srv = CreateNamedPipeW(MSG_PIPE, PIPE_ACCESS_DUPLEX, PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT,
                                  1, 4096, 4096, 0, NULL);
    t_check(srv != INVALID_HANDLE_VALUE, "CreateNamedPipe (message)", GetLastError());
    HANDLE again = CreateNamedPipeW(MSG_PIPE, PIPE_ACCESS_DUPLEX, PIPE_TYPE_MESSAGE, 1, 4096, 4096, 0, NULL);
    t_check(again == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PIPE_BUSY, "past the instance limit: ERROR_PIPE_BUSY", GetLastError());
    HANDLE bsrv = CreateNamedPipeW(BYTE_PIPE, PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE, PIPE_UNLIMITED_INSTANCES, 4096, 4096, 0, NULL);
    t_check(bsrv != INVALID_HANDLE_VALUE, "CreateNamedPipe (byte)", GetLastError());
    again = CreateNamedPipeW(BYTE_PIPE, PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE, PIPE_TYPE_BYTE,
                             PIPE_UNLIMITED_INSTANCES, 4096, 4096, 0, NULL);
    t_check(again == INVALID_HANDLE_VALUE && GetLastError() == ERROR_ACCESS_DENIED,
            "FILE_FLAG_FIRST_PIPE_INSTANCE on a used name: ERROR_ACCESS_DENIED", GetLastError());
    t_check(GetFileType(srv) == FILE_TYPE_PIPE, "GetFileType: FILE_TYPE_PIPE", GetFileType(srv));
    HANDLE none = CreateFileW(L"\\\\.\\pipe\\WbNoSuchPipe", GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    t_check(none == INVALID_HANDLE_VALUE && GetLastError() == ERROR_FILE_NOT_FOUND, "open a missing pipe: ERROR_FILE_NOT_FOUND", GetLastError());
    t_check(!WaitNamedPipeW(L"\\\\.\\pipe\\WbNoSuchPipe", 10) && GetLastError() == ERROR_FILE_NOT_FOUND,
            "WaitNamedPipe on a missing pipe: ERROR_FILE_NOT_FOUND", GetLastError());
    char buf[64];
    DWORD got = 0, w = 0;
    t_check(!ReadFile(srv, buf, sizeof buf, &got, NULL) && GetLastError() == ERROR_PIPE_LISTENING,
            "read before a client: ERROR_PIPE_LISTENING", GetLastError());

    /* ---- message pipe, client in this process ---- */
    t_check(WaitNamedPipeW(MSG_PIPE, 1000), "WaitNamedPipe: an instance is free", GetLastError());
    HANDLE cli = CreateFileW(L"\\\\.\\PIPE\\wbtestmsg", GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    t_check(cli != INVALID_HANDLE_VALUE, "CreateFile on the pipe (names are case insensitive)", GetLastError());
    t_check(!ConnectNamedPipe(srv, NULL) && GetLastError() == ERROR_PIPE_CONNECTED,
            "ConnectNamedPipe after the client: ERROR_PIPE_CONNECTED", GetLastError());
    HANDLE busy = CreateFileW(MSG_PIPE, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    t_check(busy == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PIPE_BUSY, "second client: ERROR_PIPE_BUSY", GetLastError());

    DWORD mode = PIPE_READMODE_MESSAGE;
    t_check(SetNamedPipeHandleState(cli, &mode, NULL, NULL), "SetNamedPipeHandleState(message)", GetLastError());
    WriteFile(srv, "hello message", 13, &w, NULL);
    WriteFile(srv, "second", 6, &w, NULL);
    got = 0;
    BOOL ok = ReadFile(cli, buf, 5, &got, NULL);
    t_check(!ok && GetLastError() == ERROR_MORE_DATA && got == 5 && t_memeq(buf, "hello", 5),
            "short read of a message: ERROR_MORE_DATA", got);
    ok = ReadFile(cli, buf, sizeof buf, &got, NULL);
    t_check(ok && got == 8 && t_memeq(buf, " message", 8), "the rest of the message", got);
    DWORD avail = 0, left = 0;
    char peek[4];
    ok = PeekNamedPipe(cli, peek, sizeof peek, &got, &avail, &left);
    t_check(ok && got == 4 && t_memeq(peek, "seco", 4) && left == 2, "PeekNamedPipe", got);
    ok = ReadFile(cli, buf, sizeof buf, &got, NULL);
    t_check(ok && got == 6 && t_memeq(buf, "second", 6), "message boundaries kept", got);

    WriteFile(cli, "reply", 5, &w, NULL);
    ok = ReadFile(srv, buf, sizeof buf, &got, NULL);
    t_check(ok && got == 5 && t_memeq(buf, "reply", 5), "client to server", got);
    CloseHandle(cli);
    t_check(!ReadFile(srv, buf, sizeof buf, &got, NULL) && GetLastError() == ERROR_BROKEN_PIPE,
            "client closed: ERROR_BROKEN_PIPE", GetLastError());
    t_check(DisconnectNamedPipe(srv), "DisconnectNamedPipe", GetLastError());

    /* ---- byte pipe ---- */
    HANDLE bcli = CreateFileW(BYTE_PIPE, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    t_check(bcli != INVALID_HANDLE_VALUE, "open the byte pipe", GetLastError());
    WriteFile(bsrv, "abc", 3, &w, NULL);
    WriteFile(bsrv, "def", 3, &w, NULL);
    DWORD total = 0;
    while (total < 6 && ReadFile(bcli, buf + total, sizeof buf - total, &got, NULL)) total += got;
    t_check(total == 6 && t_memeq(buf, "abcdef", 6), "byte pipe: a stream", total);
    mode = PIPE_READMODE_MESSAGE;
    t_check(!SetNamedPipeHandleState(bcli, &mode, NULL, NULL) && GetLastError() == ERROR_INVALID_PARAMETER,
            "message read mode on a byte pipe: ERROR_INVALID_PARAMETER", GetLastError());
    CloseHandle(bcli);
    CloseHandle(bsrv);

    /* ---- overlapped ConnectNamedPipe: pends, the event fires when a client opens ---- */
    HANDLE osrv = CreateNamedPipeW(L"\\\\.\\pipe\\WbOverlapped", PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                                   PIPE_TYPE_BYTE, 1, 512, 512, 0, NULL);
    OVERLAPPED ov;
    memset(&ov, 0, sizeof ov);
    ov.hEvent = CreateEventW(NULL, TRUE, TRUE, NULL);
    ok = ConnectNamedPipe(osrv, &ov);
    t_check(!ok && GetLastError() == ERROR_IO_PENDING, "overlapped ConnectNamedPipe: ERROR_IO_PENDING", GetLastError());
    t_check(WaitForSingleObject(ov.hEvent, 0) == WAIT_TIMEOUT, "the event was reset", 0);
    HANDLE ocli = CreateFileW(L"\\\\.\\pipe\\WbOverlapped", GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    t_check(ocli != INVALID_HANDLE_VALUE, "a client opens it", GetLastError());
    t_check(WaitForSingleObject(ov.hEvent, 5000) == WAIT_OBJECT_0, "the event fires", 0);
    t_check(GetOverlappedResult(osrv, &ov, &got, FALSE), "GetOverlappedResult", GetLastError());
    CloseHandle(ocli);
    CloseHandle(osrv);
    CloseHandle(ov.hEvent);

    /* ---- across processes: the child waits for the pipe, sends a ping, expects a pong ---- */
    PROCESS_INFORMATION pi;
    t_check(run_child(L"pipe", &pi), "start the pipe child", GetLastError());
    ok = ConnectNamedPipe(srv, NULL);
    t_check(ok || GetLastError() == ERROR_PIPE_CONNECTED, "ConnectNamedPipe waits for the child", GetLastError());
    ok = ReadFile(srv, buf, sizeof buf, &got, NULL);
    t_check(ok && got == 15 && t_memeq(buf, "ping from child", 15), "message from the child", got);
    WriteFile(srv, "pong", 4, &w, NULL);
    t_check(wait_child(&pi) == 0, "the child got the reply", 0);
    CloseHandle(srv);

    none = CreateFileW(MSG_PIPE, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    t_check(none == INVALID_HANDLE_VALUE && GetLastError() == ERROR_FILE_NOT_FOUND,
            "the name goes away with its last instance", GetLastError());

    /* ---- anonymous pipe: what libuv does with a child's stdout (zero-byte read, peek, EOF) ---- */
    HANDLE ar, aw;
    t_check(CreatePipe(&ar, &aw, NULL, 0), "CreatePipe", GetLastError());
    WriteFile(aw, "hi", 2, &w, NULL);
    ok = ReadFile(ar, buf, 0, &got, NULL);
    t_check(ok && got == 0, "anonymous pipe: zero-byte read with data", GetLastError());
    DWORD aavail = 0;
    ok = PeekNamedPipe(ar, NULL, 0, NULL, &aavail, NULL);
    t_check(ok && aavail == 2, "anonymous pipe: PeekNamedPipe counts the bytes", GetLastError());
    ok = ReadFile(ar, buf, sizeof buf, &got, NULL);
    t_check(ok && got == 2 && t_memeq(buf, "hi", 2), "anonymous pipe: read", got);
    CloseHandle(aw);
    ok = PeekNamedPipe(ar, NULL, 0, NULL, &aavail, NULL);
    t_check(!ok && GetLastError() == ERROR_BROKEN_PIPE, "anonymous pipe: peek after the writer closed: ERROR_BROKEN_PIPE", GetLastError());
    ok = ReadFile(ar, buf, 0, &got, NULL);
    t_check(!ok && GetLastError() == ERROR_BROKEN_PIPE, "anonymous pipe: zero-byte read at EOF: ERROR_BROKEN_PIPE", GetLastError());
    ok = ReadFile(ar, buf, sizeof buf, &got, NULL);
    t_check(!ok && GetLastError() == ERROR_BROKEN_PIPE, "anonymous pipe: read at EOF: ERROR_BROKEN_PIPE", GetLastError());
    CloseHandle(ar);

    t_out(t_failures ? "pipe_basic: FAILED\n" : "pipe_basic: all passed\n");
    ExitProcess(t_failures ? 1 : 0);
}
