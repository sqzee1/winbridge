/* wbbench.c - micro-benchmarks for the performance track (PLANO 6.1, D9).
 *
 * A CRT-free Windows program: run it on native Windows and under WinBridge
 * (`make bench`) and compare the ns/op columns. Each line is
 *   <name> <ns per operation> <operations>
 * so the output is easy to diff or feed to a script. `wbbench <filter>`
 * runs only the benchmarks whose name contains <filter>.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include <windows.h>

void *memset(void *d, int c, size_t n) { unsigned char *p = d; while (n--) *p++ = (unsigned char)c; return d; }
void *memcpy(void *d, const void *s, size_t n) { unsigned char *p = d; const unsigned char *q = s; while (n--) *p++ = *q++; return d; }

static size_t slen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
static void out(const char *s) { DWORD w; WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)slen(s), &w, NULL); }

static void out_u(unsigned long long v, int width)
{
    char b[24];
    int i = 23;
    b[i] = 0;
    do { b[--i] = (char)('0' + v % 10); v /= 10; } while (v);
    for (int pad = width - (23 - i); pad > 0; pad--) out(" ");
    out(b + i);
}

/* ns/op with one decimal */
static void out_ns(unsigned long long ns10, int width)
{
    char b[32];
    int i = 31;
    b[i] = 0;
    b[--i] = (char)('0' + ns10 % 10);
    b[--i] = '.';
    ns10 /= 10;
    do { b[--i] = (char)('0' + ns10 % 10); ns10 /= 10; } while (ns10);
    for (int pad = width - (31 - i); pad > 0; pad--) out(" ");
    out(b + i);
}

static LARGE_INTEGER freq;
static const WCHAR *filter;

static int wcontains(const char *name, const WCHAR *f)
{
    if (!f || !*f) return 1;
    for (const char *s = name; *s; s++) {
        int k = 0;
        while (f[k] && s[k] && (WCHAR)s[k] == f[k]) k++;
        if (!f[k]) return 1;
    }
    return 0;
}

static void report(const char *name, LONGLONG ticks, unsigned long long ops)
{
    unsigned long long ns10 = (unsigned long long)((double)ticks * 1e10 / (double)freq.QuadPart / (double)ops);
    out(name);
    for (int pad = 28 - (int)slen(name); pad > 0; pad--) out(" ");
    out_ns(ns10, 12);
    out_u(ops, 10);
    out("\n");
}

#define BENCH(name, ops, setup, body, teardown) do {                    \
    if (wcontains(name, filter)) {                                      \
        setup;                                                          \
        LARGE_INTEGER t0, t1;                                           \
        QueryPerformanceCounter(&t0);                                   \
        for (unsigned long long i_ = 0; i_ < (ops); i_++) { body; }     \
        QueryPerformanceCounter(&t1);                                   \
        teardown;                                                       \
        report(name, t1.QuadPart - t0.QuadPart, (ops));                 \
    }                                                                   \
} while (0)

/* ---- thread ping-pong ---- */

static HANDLE ping, pong;
static volatile LONG pp_stop;

static DWORD WINAPI ponger(void *arg)
{
    (void)arg;
    for (;;) {
        WaitForSingleObject(ping, INFINITE);
        if (pp_stop) return 0;
        SetEvent(pong);
    }
}

/* ---- files ---- */

static WCHAR dir[MAX_PATH];
static WCHAR path[MAX_PATH + 32];

static void file_name(unsigned long long n)
{
    int i = 0;
    while (dir[i]) { path[i] = dir[i]; i++; }
    const WCHAR *f = L"wbb_";
    while (*f) path[i++] = *f++;
    WCHAR d[12];
    int k = 0;
    do { d[k++] = (WCHAR)('0' + n % 10); n /= 10; } while (n);
    while (k) path[i++] = d[--k];
    path[i++] = L'.'; path[i++] = L't'; path[i++] = L'm'; path[i++] = L'p';
    path[i] = 0;
}

void start(void)
{
    QueryPerformanceFrequency(&freq);
    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    filter = argc > 1 ? argv[1] : NULL;

    out("benchmark                        ns/op       ops\n");

    /* gate: a service with no work */
    BENCH("gate.SwitchToThread", 200000, , SwitchToThread(), );
    BENCH("gate.GetCurrentProcessId", 2000000, , GetCurrentProcessId(), );
    BENCH("time.QueryPerformanceCounter", 2000000, LARGE_INTEGER q, QueryPerformanceCounter(&q), );

    /* handles and local objects */
    BENCH("handle.CreateEvent+Close", 200000, , CloseHandle(CreateEventW(NULL, FALSE, FALSE, NULL)), );
    BENCH("handle.DuplicateHandle+Close", 200000, HANDLE e = CreateEventW(NULL, FALSE, FALSE, NULL); HANDLE d,
          { DuplicateHandle(GetCurrentProcess(), e, GetCurrentProcess(), &d, 0, FALSE, DUPLICATE_SAME_ACCESS); CloseHandle(d); },
          CloseHandle(e));
    BENCH("sync.SetEvent+Wait", 500000, HANDLE e = CreateEventW(NULL, FALSE, FALSE, NULL),
          { SetEvent(e); WaitForSingleObject(e, 0); }, CloseHandle(e));
    BENCH("sync.WaitMultiple(4,any)", 300000,
          HANDLE ev[4]; for (int k = 0; k < 4; k++) ev[k] = CreateEventW(NULL, TRUE, k == 3, NULL),
          WaitForMultipleObjects(4, ev, FALSE, 0), for (int k = 0; k < 4; k++) CloseHandle(ev[k]));
    BENCH("sync.CriticalSection", 2000000, CRITICAL_SECTION cs; InitializeCriticalSection(&cs),
          { EnterCriticalSection(&cs); LeaveCriticalSection(&cs); }, DeleteCriticalSection(&cs));

    /* two threads handing an event back and forth: wakeup latency */
    if (wcontains("sync.PingPong(threads)", filter)) {
        ping = CreateEventW(NULL, FALSE, FALSE, NULL);
        pong = CreateEventW(NULL, FALSE, FALSE, NULL);
        pp_stop = 0;
        HANDLE t = CreateThread(NULL, 0, ponger, NULL, 0, NULL);
        BENCH("sync.PingPong(threads)", 50000, , { SetEvent(ping); WaitForSingleObject(pong, INFINITE); }, );
        pp_stop = 1;
        SetEvent(ping);
        WaitForSingleObject(t, INFINITE);
        CloseHandle(t); CloseHandle(ping); CloseHandle(pong);
    }

    /* named objects go through the wbserver */
    BENCH("named.CreateEvent+Close", 50000, , CloseHandle(CreateEventW(NULL, FALSE, FALSE, L"wbbench_named")), );
    BENCH("named.SetEvent+Wait", 100000, HANDLE e = CreateEventW(NULL, FALSE, FALSE, L"wbbench_named2"),
          { SetEvent(e); WaitForSingleObject(e, 0); }, CloseHandle(e));

    /* memory */
    BENCH("mem.VirtualAlloc+Free 64K", 100000, ,
          { void *p = VirtualAlloc(NULL, 65536, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
            ((volatile char *)p)[0] = 1; VirtualFree(p, 0, MEM_RELEASE); }, );
    BENCH("mem.VirtualProtect", 200000, DWORD old; char *p = VirtualAlloc(NULL, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE),
          VirtualProtect(p, 4096, (i_ & 1) ? PAGE_READWRITE : PAGE_READONLY, &old), VirtualFree(p, 0, MEM_RELEASE));
    BENCH("mem.HeapAlloc+Free 64B", 2000000, HANDLE h = GetProcessHeap(), HeapFree(h, 0, HeapAlloc(h, 0, 64)), );

    /* files: many small ones, like a program starting up */
    GetTempPathW(MAX_PATH, dir);
    static char data[4096];
    BENCH("file.Create+Write4K+Close", 2000, ,
          { file_name(i_);
            HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
            DWORD w; WriteFile(f, data, sizeof data, &w, NULL); CloseHandle(f); }, );
    BENCH("file.Open+Read4K+Close", 2000, ,
          { file_name(i_);
            HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
            DWORD r; ReadFile(f, data, sizeof data, &r, NULL); CloseHandle(f); }, );
    BENCH("file.GetFileAttributes", 20000, , { file_name(i_ % 2000); GetFileAttributesW(path); }, );
    BENCH("file.GetFileAttributes(miss)", 20000, , { file_name(100000 + i_); GetFileAttributesW(path); }, );
    if (wcontains("file.FindFirst/Next(dir)", filter)) {
        int i = 0;
        while (dir[i]) { path[i] = dir[i]; i++; }
        const WCHAR *pat = L"wbb_*.tmp";
        while (*pat) path[i++] = *pat++;
        path[i] = 0;
        unsigned long long n = 0;
        LARGE_INTEGER t0, t1;
        QueryPerformanceCounter(&t0);
        for (int rep = 0; rep < 20; rep++) {
            WIN32_FIND_DATAW fd;
            HANDLE h = FindFirstFileW(path, &fd);
            if (h == INVALID_HANDLE_VALUE) break;
            do n++; while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        QueryPerformanceCounter(&t1);
        if (n) report("file.FindFirst/Next(dir)", t1.QuadPart - t0.QuadPart, n);
    }
    BENCH("file.Delete", 2000, , { file_name(i_); DeleteFileW(path); }, );

    LocalFree(argv);
    ExitProcess(0);
}
