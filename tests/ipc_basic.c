/* ipc_basic.c - phase 6a: named events, mutexes and semaphores shared
 * between processes through the wbserver; file mappings (pagefile and
 * file backed, named and unnamed). Uses child.exe ("ipc" mode) from the
 * same directory. Output must match tests/expected/ipc_basic.out.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "testlib.h"

TESTLIB_CRT

static WCHAR child[300];

static int t_streq(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }

static void t_strcpy(char *d, const char *s) { while ((*d++ = *s++)) {} }

static BOOL run_child(const WCHAR *args, PROCESS_INFORMATION *pi)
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

static void names(void)
{
    HANDLE ev = CreateEventW(NULL, TRUE, FALSE, L"WbIpcGo");
    t_check(ev && GetLastError() == 0, "CreateEvent with a new name", GetLastError());
    HANDLE ev2 = CreateEventW(NULL, FALSE, TRUE, L"WbIpcGo");
    t_check(ev2 && ev2 != ev && GetLastError() == ERROR_ALREADY_EXISTS, "same name again: ERROR_ALREADY_EXISTS", GetLastError());
    t_check(WaitForSingleObject(ev2, 0) == WAIT_TIMEOUT, "the existing object keeps its state", 0);
    SetEvent(ev);
    t_check(WaitForSingleObject(ev2, 0) == WAIT_OBJECT_0, "two handles, one object", 0);
    ResetEvent(ev2);
    t_check(WaitForSingleObject(ev, 0) == WAIT_TIMEOUT, "reset through the other handle", 0);
    CloseHandle(ev2);

    t_check(!CreateMutexW(NULL, FALSE, L"WbIpcGo") && GetLastError() == ERROR_INVALID_HANDLE,
            "name taken by another type: ERROR_INVALID_HANDLE", GetLastError());
    t_check(!OpenEventW(EVENT_ALL_ACCESS, FALSE, L"WbIpcNone") && GetLastError() == ERROR_FILE_NOT_FOUND,
            "OpenEvent of a missing name: ERROR_FILE_NOT_FOUND", GetLastError());
    t_check(!OpenEventW(EVENT_ALL_ACCESS, FALSE, L"wbipcgo") && GetLastError() == ERROR_FILE_NOT_FOUND,
            "names are case sensitive", GetLastError());
    t_check(!OpenEventW(EVENT_ALL_ACCESS, FALSE, NULL) && GetLastError() == ERROR_INVALID_PARAMETER,
            "OpenEvent without a name: ERROR_INVALID_PARAMETER", GetLastError());
    HANDLE g = OpenEventW(SYNCHRONIZE, FALSE, L"Global\\WbIpcGo");
    t_check(g != NULL, "Global\\ and Local\\ name the same object", GetLastError());
    CloseHandle(g);
    HANDLE a = OpenEventA(SYNCHRONIZE, FALSE, "WbIpcGo");
    t_check(a != NULL, "OpenEventA", GetLastError());
    CloseHandle(a);
    /* ev stays open: the child opens it */
}

static void mixed_waits(void)
{
    HANDLE loc = CreateEventW(NULL, TRUE, FALSE, NULL);
    HANDLE named = CreateEventW(NULL, TRUE, FALSE, L"WbIpcMixed");
    HANDLE hs[2] = { loc, named };
    t_check(WaitForMultipleObjects(2, hs, FALSE, 50) == WAIT_TIMEOUT, "local + named wait times out", 0);
    SetEvent(named);
    t_check(WaitForMultipleObjects(2, hs, FALSE, 1000) == WAIT_OBJECT_0 + 1, "local + named: the named one", 0);
    SetEvent(loc);
    t_check(WaitForMultipleObjects(2, hs, FALSE, 1000) == WAIT_OBJECT_0, "local + named: lowest index wins", 0);
    t_check(WaitForMultipleObjects(2, hs, TRUE, 1000) == WAIT_OBJECT_0, "local + named WaitAll", 0);
    CloseHandle(loc);
    CloseHandle(named);
}

int start(void)
{
    t_out("ipc_basic: named objects and file mappings\n");
    DWORD n = GetModuleFileNameW(NULL, child, 300);
    while (n && child[n - 1] != '\\') n--;
    child[n] = 0;
    lstrcatW(child, L"child.exe");

    names();
    mixed_waits();

    /* ---- semaphore and mutex, before the child uses them ---- */
    HANDLE sem = CreateSemaphoreW(NULL, 0, 5, L"WbIpcSem");
    LONG prev = -1;
    t_check(sem && ReleaseSemaphore(sem, 1, &prev) && prev == 0, "named semaphore release", GetLastError());
    t_check(WaitForSingleObject(sem, 0) == WAIT_OBJECT_0 && WaitForSingleObject(sem, 0) == WAIT_TIMEOUT,
            "named semaphore count", 0);
    t_check(!ReleaseSemaphore(sem, 6, NULL) && GetLastError() == ERROR_TOO_MANY_POSTS,
            "named semaphore limit: ERROR_TOO_MANY_POSTS", GetLastError());

    HANDLE mtx = CreateMutexW(NULL, TRUE, L"WbIpcMutex");
    t_check(mtx && GetLastError() == 0, "named mutex, initially owned", GetLastError());
    t_check(WaitForSingleObject(mtx, 0) == WAIT_OBJECT_0, "owner acquires it again (recursion)", 0);
    t_check(ReleaseMutex(mtx) && ReleaseMutex(mtx), "released twice", GetLastError());
    t_check(!ReleaseMutex(mtx) && GetLastError() == ERROR_NOT_OWNER, "third release: ERROR_NOT_OWNER", GetLastError());

    /* ---- named pagefile mapping ---- */
    HANDLE map = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, 65536, L"WbIpcMap");
    t_check(map && GetLastError() == 0, "CreateFileMapping (pagefile, named)", GetLastError());
    char *p = MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, 0);
    t_check(p && ((ULONG_PTR)p & 0xFFFF) == 0, "MapViewOfFile at a 64K boundary", GetLastError());
    t_strcpy(p, "hello from parent");
    MEMORY_BASIC_INFORMATION mbi;
    memset(&mbi, 0, sizeof mbi);
    SIZE_T vq = VirtualQuery(p, &mbi, sizeof mbi);   /* before t_check: argument order is unspecified */
    t_check(vq && mbi.Type == MEM_MAPPED && mbi.State == MEM_COMMIT &&
            mbi.RegionSize == 65536 && mbi.Protect == PAGE_READWRITE, "VirtualQuery: MEM_MAPPED view", mbi.Type);
    char *q = MapViewOfFile(map, FILE_MAP_READ, 0, 0, 4096);
    t_check(q && q != p && t_streq(q, "hello from parent"), "a second view sees the same pages", 0);
    t_check(UnmapViewOfFile(q), "UnmapViewOfFile", GetLastError());
    HANDLE again = OpenFileMappingW(FILE_MAP_READ, FALSE, L"WbIpcMap");
    t_check(again != NULL, "OpenFileMapping", GetLastError());
    CloseHandle(again);
    t_check(!OpenFileMappingW(FILE_MAP_READ, FALSE, L"WbIpcNoMap") && GetLastError() == ERROR_FILE_NOT_FOUND,
            "OpenFileMapping of a missing name", GetLastError());

    /* ---- the child: waits for WbIpcGo, answers in the mapping, takes the
     * mutex, releases the semaphore by 2, sets WbIpcDone, exits holding the mutex */
    HANDLE ev = OpenEventW(EVENT_ALL_ACCESS, FALSE, L"WbIpcGo");
    HANDLE done = CreateEventW(NULL, TRUE, FALSE, L"WbIpcDone");
    PROCESS_INFORMATION pi;
    t_check(run_child(L"ipc", &pi), "start the child", GetLastError());
    SetEvent(ev);
    t_check(WaitForSingleObject(done, 10000) == WAIT_OBJECT_0, "the child set a named event", 0);
    t_check(t_streq(p + 256, "child saw: hello from parent"), "the child wrote into the shared mapping", 0);
    t_check(WaitForSingleObject(sem, 0) == WAIT_OBJECT_0 && WaitForSingleObject(sem, 0) == WAIT_OBJECT_0 &&
            WaitForSingleObject(sem, 0) == WAIT_TIMEOUT, "the child released the named semaphore by 2", 0);
    DWORD code = 0xDEAD;
    WaitForSingleObject(pi.hProcess, 10000);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    t_check(code == 0, "child exit code 0", code);
    t_check(WaitForSingleObject(mtx, 10000) == WAIT_ABANDONED, "mutex left by a dead process: WAIT_ABANDONED", 0);
    t_check(ReleaseMutex(mtx), "the abandoned mutex is now ours", GetLastError());
    UnmapViewOfFile(p);
    CloseHandle(map);

    /* ---- unnamed pagefile mapping ---- */
    HANDLE anon = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, 0x20000, NULL);
    t_check(anon && GetLastError() == 0, "CreateFileMapping (unnamed)", GetLastError());
    char *a1 = MapViewOfFile(anon, FILE_MAP_WRITE, 0, 0x10000, 0);
    char *a2 = MapViewOfFile(anon, FILE_MAP_READ, 0, 0, 0);
    if (a1) a1[5] = 'X';
    t_check(a1 && a2 && a2[0x10005] == 'X', "view at offset 64K", 0);
    t_check(!MapViewOfFile(anon, FILE_MAP_READ, 0, 0x1000, 0) && GetLastError() == ERROR_MAPPED_ALIGNMENT,
            "offset not 64K aligned: ERROR_MAPPED_ALIGNMENT", GetLastError());
    UnmapViewOfFile(a1);
    UnmapViewOfFile(a2);
    CloseHandle(anon);
    t_check(!CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, 0, NULL) && GetLastError() == ERROR_INVALID_PARAMETER,
            "pagefile mapping of size 0: ERROR_INVALID_PARAMETER", GetLastError());
    t_check(!UnmapViewOfFile((void *)0x12340000) && GetLastError() == ERROR_INVALID_ADDRESS,
            "UnmapViewOfFile of no view: ERROR_INVALID_ADDRESS", GetLastError());

    /* ---- file-backed mapping ---- */
    HANDLE f = CreateFileW(L"C:\\ipc_map.bin", GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD w = 0;
    WriteFile(f, "file", 4, &w, NULL);
    HANDLE fm = CreateFileMappingW(f, NULL, PAGE_READWRITE, 0, 8192, NULL);
    t_check(fm != NULL, "CreateFileMapping of a file", GetLastError());
    t_check(GetFileSize(f, NULL) == 8192, "the mapping grows the file", GetFileSize(f, NULL));
    char *v = MapViewOfFile(fm, FILE_MAP_WRITE, 0, 0, 0);
    t_check(v && v[0] == 'f' && v[3] == 'e' && v[4] == 0, "the view shows the file", 0);
    if (v) v[4] = '!';
    t_check(FlushViewOfFile(v, 0), "FlushViewOfFile", GetLastError());
    UnmapViewOfFile(v);
    CloseHandle(fm);
    char buf[8] = { 0 };
    SetFilePointer(f, 0, NULL, FILE_BEGIN);
    t_check(ReadFile(f, buf, 5, &w, NULL) && w == 5 && t_streq(buf, "file!"), "writes through the view reach the file", w);

    HANDLE ro = CreateFileMappingW(f, NULL, PAGE_READONLY, 0, 0, NULL);
    t_check(ro != NULL, "read-only mapping of the file", GetLastError());
    t_check(!MapViewOfFile(ro, FILE_MAP_WRITE, 0, 0, 0) && GetLastError() == ERROR_ACCESS_DENIED,
            "write view of a read-only mapping: ERROR_ACCESS_DENIED", GetLastError());
    char *c = MapViewOfFile(ro, FILE_MAP_COPY, 0, 0, 0);
    if (c) c[0] = 'F';
    SetFilePointer(f, 0, NULL, FILE_BEGIN);
    buf[0] = 0;
    ReadFile(f, buf, 1, &w, NULL);
    t_check(c && c[0] == 'F' && buf[0] == 'f', "FILE_MAP_COPY: private copy, file untouched", 0);
    UnmapViewOfFile(c);
    CloseHandle(ro);
    CloseHandle(f);
    DeleteFileW(L"C:\\ipc_map.bin");

    CloseHandle(ev);
    CloseHandle(done);
    CloseHandle(sem);
    CloseHandle(mtx);

    t_out(t_failures ? "ipc_basic: FAILED\n" : "ipc_basic: all passed\n");
    ExitProcess(t_failures ? 1 : 0);
}
