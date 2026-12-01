/* exit_threads.c - ExitProcess with other threads still running. Windows
 * stops every other thread (NtTerminateProcess(NULL)) before the DLL
 * detach notifications, so a detach routine that waits for a worker returns
 * at once. The checks run in the exe's TLS callback at DLL_PROCESS_DETACH,
 * on workers that sleep, wait on an event, spin in user mode and hold a
 * mutex (abandoning it is not done yet: sync.c keeps no owned-mutant
 * list). Output must match tests/expected/exit_threads.out (written by hand
 * from the documented behavior, not yet recorded on native Windows).
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "testlib.h"

TESTLIB_CRT

enum { SLEEPER, WAITER, SPINNER, OWNER, N };

static HANDLE workers[N];
static HANDLE never;            /* event nobody sets */
static HANDLE mutex;
static HANDLE owned;            /* set once OWNER holds the mutex */
static volatile LONG spinning;

static DWORD WINAPI sleeper(void *arg) { (void)arg; Sleep(INFINITE); return 1; }
static DWORD WINAPI waiter(void *arg) { (void)arg; WaitForSingleObject(never, INFINITE); return 1; }

static DWORD WINAPI spinner(void *arg)
{
    (void)arg;
    InterlockedExchange(&spinning, 1);
    for (volatile unsigned long long i = 0;; i++) {}
    return 1;
}

static DWORD WINAPI owner(void *arg)
{
    (void)arg;
    WaitForSingleObject(mutex, INFINITE);
    SetEvent(owned);
    Sleep(INFINITE);
    return 1;
}

static void NTAPI on_tls(void *module, DWORD reason, void *reserved)
{
    (void)module; (void)reserved;
    if (reason != DLL_PROCESS_DETACH) return;
    static const char *const names[N] = { "sleeping", "waiting", "spinning", "mutex-owning" };
    char what[64];
    for (int i = 0; i < N; i++) {
        DWORD r = WaitForSingleObject(workers[i], 5000);
        const char *n = names[i];
        int k = 0;
        for (const char *s = n; *s; s++) what[k++] = *s;
        for (const char *s = " thread gone at detach"; *s; s++) what[k++] = *s;
        what[k] = 0;
        t_check(r == WAIT_OBJECT_0, what, r);
        DWORD code = 99;
        GetExitCodeThread(workers[i], &code);
        k = 0;
        for (const char *s = n; *s; s++) what[k++] = *s;
        for (const char *s = " thread exit code is the process's"; *s; s++) what[k++] = *s;
        what[k] = 0;
        t_check(code == 0, what, code);
    }
    t_check(ResumeThread(workers[SLEEPER]) != (DWORD)-1, "ResumeThread on a stopped thread", 0);
    DWORD r = WaitForSingleObject(workers[SLEEPER], 0);
    t_check(r == WAIT_OBJECT_0, "still gone after ResumeThread", r);
    t_out("detach done\n");
}

static PIMAGE_TLS_CALLBACK tls_callbacks[] = { on_tls, NULL };
TESTLIB_TLS_DIRECTORY(tls_callbacks)

void start(void)
{
    never = CreateEventW(NULL, TRUE, FALSE, NULL);
    owned = CreateEventW(NULL, TRUE, FALSE, NULL);
    mutex = CreateMutexW(NULL, FALSE, NULL);
    LPTHREAD_START_ROUTINE fn[N] = { sleeper, waiter, spinner, owner };
    for (int i = 0; i < N; i++) workers[i] = CreateThread(NULL, 0, fn[i], NULL, 0, NULL);
    WaitForSingleObject(owned, INFINITE);
    while (!InterlockedCompareExchange(&spinning, 0, 0)) Sleep(1);
    Sleep(50);
    DWORD r = WaitForMultipleObjects(N, workers, FALSE, 0);
    t_check(r == WAIT_TIMEOUT, "workers running before ExitProcess", r);
    t_out("calling ExitProcess\n");
    ExitProcess(0);
}
