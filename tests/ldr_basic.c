/* ldr_basic.c - phase 3 exit test: the ntdll loader and kernel32.dll.
 *
 * Static import of ldr_dll.dll (DllMain, TLS, ordinals, forwarders), an
 * API-set import, LoadLibrary/GetProcAddress/FreeLibrary of ldr_dll2.dll,
 * PEB loader lists, threads with DLL_THREAD_ATTACH/DETACH and fresh TLS,
 * heap, critical sections, TLS slots. Output is compared byte for byte
 * with tests/expected/ldr_basic.out, so nothing machine-specific is printed.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "testlib.h"

TESTLIB_CRT

/* exe's own static TLS + callback */
static volatile int exe_tls_attached, exe_tls_threads;
static void NTAPI exe_tls_callback(PVOID h, DWORD reason, PVOID r)
{
    (void)h; (void)r;
    if (reason == DLL_PROCESS_ATTACH) exe_tls_attached = 1;
    if (reason == DLL_THREAD_ATTACH) __atomic_add_fetch(&exe_tls_threads, 1, __ATOMIC_SEQ_CST);
}
static PIMAGE_TLS_CALLBACK exe_tls_callbacks[] = { exe_tls_callback, NULL };
TESTLIB_TLS_DIRECTORY(exe_tls_callbacks)
__attribute__((section(".tls$B"))) int exe_tls_value = 555;

/* imports from ldr_dll.dll */
__declspec(dllimport) int  dll_add(int, int);
__declspec(dllimport) int  dll_get_tls(void);
__declspec(dllimport) void dll_set_tls(int);
__declspec(dllimport) LONG dll_counter(int);

/* <windows.h> has no UNICODE_STRING (that is winternl.h); the layout is fixed */
typedef struct { USHORT Length, MaximumLength; PWSTR Buffer; } t_ustr;
typedef struct { LIST_ENTRY links[3]; PVOID base; PVOID entry; ULONG size; t_ustr full, name; } ldr_entry;

static void print_list(const char *title, int which)
{
    char *peb = *(char **)((char *)t_teb() + 0x60);
    char *ldr = *(char **)(peb + 0x18);
    LIST_ENTRY *head = (LIST_ENTRY *)(ldr + 0x10 + 0x10 * which);
    t_out(title);
    for (LIST_ENTRY *le = head->Flink; le != head; le = le->Flink) {
        ldr_entry *e = (ldr_entry *)((char *)le - 0x10 * which);
        char buf[64];
        size_t n = e->name.Length / 2 < 63 ? e->name.Length / 2 : 63;
        for (size_t i = 0; i < n; i++) buf[i] = (char)e->name.Buffer[i];
        buf[n] = 0;
        t_out(" ");
        t_out(buf);
    }
    t_out("\n");
}

/* ---------------- threads ---------------- */

static volatile int thread_saw_tls, thread_saw_exe_tls;
static DWORD tls_slot;
static volatile LPVOID thread_saw_slot = (LPVOID)1;

static DWORD WINAPI worker(LPVOID arg)
{
    thread_saw_tls = dll_get_tls();           /* fresh copy of the template */
    thread_saw_exe_tls = *TESTLIB_TLS_PTR(exe_tls_value);
    thread_saw_slot = TlsGetValue(tls_slot);  /* slot values are per thread */
    return (DWORD)(uintptr_t)arg;
}

static CRITICAL_SECTION cs;
static volatile LONG shared_counter;

static DWORD WINAPI cs_worker(LPVOID arg)
{
    (void)arg;
    for (int i = 0; i < 2000; i++) {
        EnterCriticalSection(&cs);
        EnterCriticalSection(&cs);            /* recursion */
        LONG v = shared_counter;
        if ((i & 127) == 0) SwitchToThread();
        shared_counter = v + 1;
        LeaveCriticalSection(&cs);
        LeaveCriticalSection(&cs);
    }
    return 0;
}

/* ---------------- tests ---------------- */

static void test_static_dll(void)
{
    t_check(exe_tls_attached, "exe TLS callback ran before the entry point", 0);
    t_check(dll_counter(0) == 1, "ldr_dll DllMain(PROCESS_ATTACH) called once", dll_counter(0));
    t_check(dll_counter(3) == 1, "ldr_dll TLS callback (PROCESS_ATTACH) called once", dll_counter(3));
    t_check(dll_add(2, 3) == 5, "static import dll_add(2, 3) == 5", 0);
    t_check(dll_get_tls() == 1234, "DLL static TLS initialized from template", dll_get_tls());
    t_check(*TESTLIB_TLS_PTR(exe_tls_value) == 555, "exe static TLS initialized from template", 0);
}

static void test_dynamic(void)
{
    HMODULE h1 = GetModuleHandleA("ldr_dll.dll");
    HMODULE h2 = LoadLibraryA("LDR_DLL");              /* case + implicit .dll */
    t_check(h1 && h1 == h2, "GetModuleHandle == LoadLibrary for a loaded DLL", 0);

    int (*mul)(int, int) = (int (*)(int, int))GetProcAddress(h1, "dll_mul");
    int (*mul7)(int, int) = (int (*)(int, int))GetProcAddress(h1, MAKEINTRESOURCEA(7));
    t_check(mul && mul == mul7 && mul(6, 7) == 42, "GetProcAddress by name and by ordinal", 0);

    FARPROC fwd = GetProcAddress(h1, "dll_fwd_pid");
    FARPROC real = GetProcAddress(GetModuleHandleA("kernel32.dll"), "GetCurrentProcessId");
    t_check(fwd && fwd == real && ((DWORD (*)(void))fwd)() == GetCurrentProcessId(),
            "forwarder ldr_dll.dll_fwd_pid -> kernel32.GetCurrentProcessId", 0);

    SetLastError(0);
    t_check(GetProcAddress(h1, "no_such_export") == NULL && GetLastError() == ERROR_PROC_NOT_FOUND,
            "missing export -> ERROR_PROC_NOT_FOUND", GetLastError());
    t_check(LoadLibraryA("does_not_exist.dll") == NULL && GetLastError() == ERROR_MOD_NOT_FOUND,
            "missing DLL -> ERROR_MOD_NOT_FOUND", GetLastError());
    FreeLibrary(h2);                                   /* static import stays loaded */
    t_check(GetModuleHandleA("ldr_dll.dll") == h1, "FreeLibrary does not unload a static import", 0);

    HMODULE d2 = LoadLibraryA("ldr_dll2.dll");
    int (*v)(void) = d2 ? (int (*)(void))GetProcAddress(d2, "dll2_value") : NULL;
    t_check(v && v() == 42, "LoadLibrary(ldr_dll2.dll) + GetProcAddress", 0);
    HMODULE d2b = LoadLibraryA("ldr_dll2.dll");
    FreeLibrary(d2b);
    t_check(GetModuleHandleA("ldr_dll2.dll") == d2, "refcount: still loaded after one of two FreeLibrary", 0);
    FreeLibrary(d2);
    t_check(GetModuleHandleA("ldr_dll2.dll") == NULL, "unloaded after the last FreeLibrary", 0);
}

static void test_apiset_and_lists(void)
{
    DWORD teb_tid = (DWORD)*(ULONG_PTR *)((char *)t_teb() + 0x48);
    t_check(GetCurrentThreadId() == teb_tid, "api-ms-win-core-processthreads import resolves to kernel32", 0);

    print_list("load order:", 0);
    print_list("init order:", 2);

    char path[260];
    DWORD n = GetModuleFileNameA(NULL, path, sizeof path);
    const char *tail = "\\ldr_basic.exe";
    size_t tl = t_strlen(tail);
    int ok = n > tl;
    for (size_t i = 0; ok && i < tl; i++) ok = path[n - tl + i] == tail[i];
    t_check(ok, "GetModuleFileName(NULL) ends with \\ldr_basic.exe", n);

    char tiny[4];
    n = GetModuleFileNameA(NULL, tiny, sizeof tiny);
    t_check(n == 4 && tiny[3] == 0 && GetLastError() == ERROR_INSUFFICIENT_BUFFER,
            "GetModuleFileName truncates with ERROR_INSUFFICIENT_BUFFER", n);
}

static void test_threads(void)
{
    tls_slot = TlsAlloc();
    TlsSetValue(tls_slot, (LPVOID)0x1234);
    dll_set_tls(99);                                   /* main thread's copy only */

    LONG attach0 = dll_counter(1), detach0 = dll_counter(2);
    DWORD tid = 0;
    HANDLE th = CreateThread(NULL, 0, worker, (LPVOID)7, 0, &tid);
    t_check(th != NULL && tid != 0, "CreateThread returns handle and thread id", tid);
    t_check(WaitForSingleObject(th, 5000) == WAIT_OBJECT_0, "WaitForSingleObject on the thread", 0);

    DWORD code = 0;
    GetExitCodeThread(th, &code);
    t_check(code == 7, "GetExitCodeThread == thread return value", code);
    t_check(GetThreadId(th) == tid, "GetThreadId matches CreateThread's id", 0);
    CloseHandle(th);

    t_check(thread_saw_tls == 1234 && dll_get_tls() == 99, "new thread gets its own DLL TLS block", thread_saw_tls);
    t_check(thread_saw_exe_tls == 555, "new thread gets its own exe TLS block", thread_saw_exe_tls);
    t_check(thread_saw_slot == NULL && TlsGetValue(tls_slot) == (LPVOID)0x1234, "TLS slots are per thread", 0);
    t_check(dll_counter(1) == attach0 + 1 && dll_counter(2) == detach0 + 1, "DllMain THREAD_ATTACH/DETACH", 0);
    t_check(exe_tls_threads >= 1, "exe TLS callback THREAD_ATTACH", 0);
    TlsFree(tls_slot);

    InitializeCriticalSection(&cs);
    HANDLE ws[4];
    for (int i = 0; i < 4; i++) ws[i] = CreateThread(NULL, 0, cs_worker, NULL, 0, NULL);
    DWORD r = WaitForMultipleObjects(4, ws, TRUE, 20000);
    t_check(r == WAIT_OBJECT_0 && shared_counter == 8000, "4 threads x 2000 under a recursive critical section", shared_counter);
    for (int i = 0; i < 4; i++) CloseHandle(ws[i]);
    DeleteCriticalSection(&cs);
}

static void test_heap_and_sync(void)
{
    HANDLE heap = GetProcessHeap();
    unsigned char *p = HeapAlloc(heap, HEAP_ZERO_MEMORY, 100);
    int zero = p != NULL;
    for (int i = 0; zero && i < 100; i++) zero = p[i] == 0;
    t_check(zero && HeapSize(heap, 0, p) == 100, "HeapAlloc zeroed, HeapSize exact", 0);
    for (int i = 0; i < 100; i++) p[i] = (unsigned char)i;
    p = HeapReAlloc(heap, 0, p, 5000);
    int kept = p != NULL;
    for (int i = 0; kept && i < 100; i++) kept = p[i] == i;
    t_check(kept && HeapSize(heap, 0, p) == 5000, "HeapReAlloc grows and keeps contents", 0);
    t_check(HeapFree(heap, 0, p), "HeapFree", 0);

    void *big = HeapAlloc(heap, 0, 3 << 20);
    t_check(big && ((ULONG_PTR)big & 15) == 0 && HeapFree(heap, 0, big), "3 MiB block, 16-byte aligned", 0);

    int ok = 1;
    static void *blocks[500];   /* static: no CRT, so stack frames stay under 4 KiB */
    for (int i = 0; i < 500; i++) { blocks[i] = HeapAlloc(heap, 0, (SIZE_T)(i * 37 % 3000) + 1); ok &= blocks[i] != NULL; }
    for (int i = 0; i < 500; i += 2) ok &= HeapFree(heap, 0, blocks[i]);
    for (int i = 0; i < 500; i += 2) { blocks[i] = HeapAlloc(heap, 0, 64); ok &= blocks[i] != NULL; }
    for (int i = 0; i < 500; i++) ok &= HeapFree(heap, 0, blocks[i]);
    t_check(ok, "500 mixed allocations / frees", 0);

    HANDLE priv = HeapCreate(0, 0, 0);
    void *q = priv ? HeapAlloc(priv, 0, 64) : NULL;
    t_check(q && HeapDestroy(priv), "HeapCreate / HeapDestroy", 0);

    HANDLE ev = CreateEventA(NULL, TRUE, FALSE, NULL);
    t_check(WaitForSingleObject(ev, 10) == WAIT_TIMEOUT, "unsignaled event times out", 0);
    SetEvent(ev);
    t_check(WaitForSingleObject(ev, 0) == WAIT_OBJECT_0, "manual-reset event stays signaled", 0);
    CloseHandle(ev);

    void *vm = VirtualAlloc(NULL, 1 << 16, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    MEMORY_BASIC_INFORMATION mbi;
    t_check(vm && VirtualQuery(vm, &mbi, sizeof mbi) == sizeof mbi && mbi.State == MEM_COMMIT,
            "VirtualAlloc + VirtualQuery", 0);
    t_check(VirtualFree(vm, 0, MEM_RELEASE), "VirtualFree", 0);

    WCHAR w[16];
    int wn = MultiByteToWideChar(CP_UTF8, 0, "a\xC3\xA7\xC3\xA3o", -1, w, 16);   /* "ação" */
    char back[16];
    int bn = WideCharToMultiByte(CP_UTF8, 0, w, -1, back, 16, NULL, NULL);
    t_check(wn == 5 && w[1] == 0xE7 && bn == 7 && back[1] == '\xC3', "UTF-8 <-> UTF-16 round trip", wn);
}

int start(void)
{
    t_out("ldr_basic: ntdll loader + kernel32.dll\n");
    test_static_dll();
    test_dynamic();
    test_apiset_and_lists();
    test_threads();
    test_heap_and_sync();
    t_out(t_failures ? "ldr_basic: FAILED\n" : "ldr_basic: all checks passed\n");
    ExitProcess((UINT)t_failures);
}
