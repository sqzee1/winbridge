/* job_basic.c - phase 10: job objects. A job with KILL_ON_JOB_CLOSE gets a
 * child (this exe, sleeping) assigned; the limits read back, the process
 * list and accounting count it, and closing the last handle kills it. A
 * second job holds the current process, so a child created afterwards
 * joins it by itself. Output must match tests/expected/job_basic.out.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "testlib.h"

TESTLIB_CRT

static WCHAR self[300];

static BOOL spawn(PROCESS_INFORMATION *pi)
{
    WCHAR line[400];
    lstrcpyW(line, L"\"");
    lstrcatW(line, self);
    lstrcatW(line, L"\" sleep");
    STARTUPINFOW si;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    return CreateProcessW(NULL, line, NULL, NULL, FALSE, 0, NULL, NULL, &si, pi);
}

static void parent(void)
{
    HANDLE job = CreateJobObjectW(NULL, NULL);
    t_check(job != NULL, "CreateJobObjectW", GetLastError());

    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li;
    memset(&li, 0, sizeof li);
    li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    t_check(SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li),
            "set KILL_ON_JOB_CLOSE", GetLastError());
    JOBOBJECT_BASIC_LIMIT_INFORMATION bl;
    DWORD ret = 0;
    t_check(QueryInformationJobObject(job, JobObjectBasicLimitInformation, &bl, sizeof bl, &ret) &&
            ret == sizeof bl && bl.LimitFlags == JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE, "limits read back", bl.LimitFlags);
    t_check(!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, 8) &&
            GetLastError() == ERROR_BAD_LENGTH, "short buffer is refused", GetLastError());

    BOOL in = TRUE;
    t_check(IsProcessInJob(GetCurrentProcess(), job, &in) && !in, "this process is not in it", in);

    PROCESS_INFORMATION pi;
    t_check(spawn(&pi), "CreateProcess", GetLastError());
    t_check(AssignProcessToJobObject(job, pi.hProcess), "AssignProcessToJobObject", GetLastError());
    t_check(IsProcessInJob(pi.hProcess, job, &in) && in, "the child is in the job", in);

    struct { DWORD assigned, listed; ULONG_PTR ids[4]; } list;
    t_check(QueryInformationJobObject(job, JobObjectBasicProcessIdList, &list, sizeof list, NULL) &&
            list.assigned == 1 && list.listed == 1 && list.ids[0] == pi.dwProcessId, "process id list", list.assigned);
    JOBOBJECT_BASIC_ACCOUNTING_INFORMATION acc;
    t_check(QueryInformationJobObject(job, JobObjectBasicAccountingInformation, &acc, sizeof acc, NULL) &&
            acc.TotalProcesses == 1 && acc.ActiveProcesses == 1, "accounting: 1 total, 1 active", acc.ActiveProcesses);
    t_check(WaitForSingleObject(pi.hProcess, 200) == WAIT_TIMEOUT, "the child keeps running", 0);

    t_check(CloseHandle(job), "close the last job handle", GetLastError());
    t_check(WaitForSingleObject(pi.hProcess, 5000) == WAIT_OBJECT_0, "the child was killed with the job", 0);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);

    /* TerminateJobObject sets the exit code */
    job = CreateJobObjectW(NULL, NULL);
    t_check(spawn(&pi) && AssignProcessToJobObject(job, pi.hProcess), "second child assigned", GetLastError());
    t_check(TerminateJobObject(job, 33), "TerminateJobObject", GetLastError());
    t_check(WaitForSingleObject(pi.hProcess, 5000) == WAIT_OBJECT_0, "it ends", 0);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    t_check(code == 33, "with the job's exit code", code);
    t_check(QueryInformationJobObject(job, JobObjectBasicAccountingInformation, &acc, sizeof acc, NULL) &&
            acc.ActiveProcesses == 0 && acc.TotalTerminatedProcesses == 1, "accounting: 0 active, 1 terminated",
            acc.TotalTerminatedProcesses);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    CloseHandle(job);

    /* a member's children join its job */
    HANDLE mine = CreateJobObjectW(NULL, NULL);
    t_check(AssignProcessToJobObject(mine, GetCurrentProcess()), "assign the current process", GetLastError());
    t_check(IsProcessInJob(GetCurrentProcess(), NULL, &in) && in, "IsProcessInJob(NULL): in a job", in);
    t_check(spawn(&pi), "create a child", GetLastError());
    t_check(IsProcessInJob(pi.hProcess, mine, &in) && in, "the child joined the job", in);
    TerminateProcess(pi.hProcess, 0);
    WaitForSingleObject(pi.hProcess, 5000);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
}

void start(void)
{
    GetModuleFileNameW(NULL, self, 300);
    const WCHAR *cl = GetCommandLineW();
    if (*cl == '"') { cl++; while (*cl && *cl != '"') cl++; if (*cl) cl++; }
    else while (*cl && *cl != ' ') cl++;
    while (*cl == ' ') cl++;
    if (cl[0] == 's' && cl[1] == 'l') { Sleep(30000); ExitProcess(5); }
    parent();
    t_out(t_failures ? "job_basic: FAILED\n" : "job_basic: all passed\n");
    ExitProcess(t_failures != 0);
}
