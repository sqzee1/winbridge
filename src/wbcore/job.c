#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
/* job.c - job objects (phase 10).
 *
 * A job keeps references to the process objects assigned to it. Processes
 * a member creates join the same job (unless created with
 * CREATE_BREAKAWAY_FROM_JOB); when the current process itself is in a
 * job, its children are added as they are created. Limits are stored and
 * reported back; the one that acts is JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE:
 * when the last handle goes, every live member is killed, as Windows
 * does. Jobs live in their creator's process only (a name is accepted but
 * not shared with other processes), and nothing is posted to an
 * associated completion port yet.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define _GNU_SOURCE
#include "wbcore.h"

#include <signal.h>
#include <stdlib.h>
#include <string.h>

#define JobObjectBasicAccountingInformation   1
#define JobObjectBasicLimitInformation        2
#define JobObjectBasicProcessIdList           3
#define JobObjectBasicUIRestrictions          4
#define JobObjectAssociateCompletionPortInformation 7
#define JobObjectBasicAndIoAccountingInformation 8
#define JobObjectExtendedLimitInformation     9
#define JobObjectCpuRateControlInformation    15
#define JobObjectNotificationLimitInformation 12
#define JobObjectLimitViolationInformation    13

#define JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE    0x00002000

#ifndef STATUS_INVALID_INFO_CLASS
#define STATUS_INVALID_INFO_CLASS ((NTSTATUS)0xC0000003)
#endif
#ifndef STATUS_PROCESS_IN_JOB
#define STATUS_PROCESS_NOT_IN_JOB ((NTSTATUS)0x00000123)
#define STATUS_PROCESS_IN_JOB     ((NTSTATUS)0x00000124)
#endif

struct wb_job {
    wb_object **procs;
    size_t      n, cap;
    uint8_t     limits[144];           /* JOBOBJECT_EXTENDED_LIMIT_INFORMATION; BASIC is its first 64 bytes */
    ULONG       ui;
    wb_object  *port;
    ULONG_PTR   key;
    ULONG       total, terminated;
};

static pthread_mutex_t job_lock = PTHREAD_MUTEX_INITIALIZER;
static wb_object *self_job;            /* the job the current process is in */

static ULONG limit_flags(struct wb_job *j) { ULONG f; memcpy(&f, j->limits + 16, 4); return f; }

static int add_locked(struct wb_job *j, wb_object *p)
{
    for (size_t i = 0; i < j->n; i++) if (j->procs[i] == p) return 1;
    if (j->n == j->cap) {
        size_t cap = j->cap ? j->cap * 2 : 8;
        wb_object **v = realloc(j->procs, cap * sizeof *v);
        if (!v) return 0;
        j->procs = v;
        j->cap = cap;
    }
    wb_obj_ref(p);
    j->procs[j->n++] = p;
    j->total++;
    return 1;
}

static int alive(wb_object *p) { return p->u.process.self || !p->u.process.exited; }

static void kill_member(wb_object *p, NTSTATUS code)
{
    if (p->u.process.self) return;     /* the caller decides about itself */
    pthread_mutex_lock(&wb_disp_lock);
    if (!p->u.process.exited) {
        p->u.process.killed = 1;
        p->u.process.forced_code = code;
        if (getenv("WB_DEBUG"))
            fprintf(stderr, "winbridge: process %d kills job member %d (%#x)\n",
                    (int)getpid(), (int)p->u.process.pid, (unsigned)code);
        kill(p->u.process.pid, SIGKILL);
    }
    pthread_mutex_unlock(&wb_disp_lock);
}

void wb_job_destroy(wb_object *o)
{
    struct wb_job *j = o->u.job;
    if (!j) return;
    if (limit_flags(j) & JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE)
        for (size_t i = 0; i < j->n; i++) kill_member(j->procs[i], 0);
    for (size_t i = 0; i < j->n; i++) wb_obj_release(j->procs[i]);
    if (j->port) wb_obj_release(j->port);
    free(j->procs);
    free(j);
}

/* a process this one just created: it joins our job unless it broke away */
void wb_job_on_child(wb_object *p, int breakaway)
{
    pthread_mutex_lock(&job_lock);
    if (self_job && !breakaway) add_locked(self_job->u.job, p);
    pthread_mutex_unlock(&job_lock);
}

NTSTATUS wb_NtCreateJobObject(PHANDLE JobHandle, ACCESS_MASK DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes)
{
    (void)DesiredAccess;
    if (!JobHandle) return STATUS_ACCESS_VIOLATION;
    wb_object *o = wb_obj_new(WB_OBJ_JOB);
    if (!o) return STATUS_NO_MEMORY;
    o->u.job = calloc(1, sizeof *o->u.job);
    if (!o->u.job) { wb_obj_release(o); return STATUS_NO_MEMORY; }
    HANDLE h;
    NTSTATUS st = wb_handle_alloc(o, &h);
    wb_obj_release(o);
    if (NT_SUCCESS(st)) *JobHandle = h;
    return wb_handle_apply_oa(st, JobHandle, ObjectAttributes);
}

NTSTATUS wb_NtOpenJobObject(PHANDLE JobHandle, ACCESS_MASK DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes)
{
    (void)JobHandle; (void)DesiredAccess; (void)ObjectAttributes;
    return STATUS_OBJECT_NAME_NOT_FOUND;
}

NTSTATUS wb_NtAssignProcessToJobObject(HANDLE JobHandle, HANDLE ProcessHandle)
{
    NTSTATUS st;
    wb_object *j = wb_handle_ref(JobHandle, WB_OBJ_JOB, &st);
    if (!j) return st;
    wb_object *p = wb_process_ref(ProcessHandle, &st);
    if (!p) { wb_obj_release(j); return st; }
    pthread_mutex_lock(&job_lock);
    st = add_locked(j->u.job, p) ? STATUS_SUCCESS : STATUS_NO_MEMORY;
    if (NT_SUCCESS(st) && p->u.process.self && !self_job) { self_job = j; wb_obj_ref(j); }
    pthread_mutex_unlock(&job_lock);
    wb_obj_release(p);
    wb_obj_release(j);
    return st;
}

NTSTATUS wb_NtTerminateJobObject(HANDLE JobHandle, NTSTATUS ExitStatus)
{
    NTSTATUS st;
    wb_object *j = wb_handle_ref(JobHandle, WB_OBJ_JOB, &st);
    if (!j) return st;
    int self = 0;
    pthread_mutex_lock(&job_lock);
    struct wb_job *jj = j->u.job;
    for (size_t i = 0; i < jj->n; i++) {
        if (!alive(jj->procs[i])) continue;
        if (jj->procs[i]->u.process.self) self = 1;
        else { kill_member(jj->procs[i], ExitStatus); jj->terminated++; }
    }
    pthread_mutex_unlock(&job_lock);
    wb_obj_release(j);
    if (self) wb_process_exit(ExitStatus);
    return STATUS_SUCCESS;
}

NTSTATUS wb_NtIsProcessInJob(HANDLE ProcessHandle, HANDLE JobHandle)
{
    NTSTATUS st;
    wb_object *p = wb_process_ref(ProcessHandle, &st);
    if (!p) return STATUS_INVALID_HANDLE;
    wb_object *j = NULL;
    if (JobHandle && !(j = wb_handle_ref(JobHandle, WB_OBJ_JOB, &st))) { wb_obj_release(p); return st; }
    int in = 0;
    pthread_mutex_lock(&job_lock);
    if (j) {
        for (size_t i = 0; i < j->u.job->n && !in; i++)
            in = j->u.job->procs[i]->u.process.pid == p->u.process.pid;
    } else {
        in = p->u.process.self && self_job;
    }
    pthread_mutex_unlock(&job_lock);
    if (j) wb_obj_release(j);
    wb_obj_release(p);
    return in ? STATUS_PROCESS_IN_JOB : STATUS_PROCESS_NOT_IN_JOB;
}

NTSTATUS wb_NtQueryInformationJobObject(HANDLE JobHandle, ULONG JobInformationClass, PVOID JobInformation,
                                        ULONG JobInformationLength, PULONG ReturnLength)
{
    NTSTATUS st;
    wb_object *j = JobHandle ? wb_handle_ref(JobHandle, WB_OBJ_JOB, &st) : NULL;
    if (!j) {
        if (JobHandle) return st;
        pthread_mutex_lock(&job_lock);              /* NULL: the current process's job */
        if (self_job) { j = self_job; wb_obj_ref(j); }
        pthread_mutex_unlock(&job_lock);
        if (!j) return STATUS_ACCESS_DENIED;
    }
    struct wb_job *jj = j->u.job;
    uint8_t buf[176];
    ULONG len = 0;
    memset(buf, 0, sizeof buf);
    st = STATUS_SUCCESS;
    pthread_mutex_lock(&job_lock);
    ULONG active = 0;
    for (size_t i = 0; i < jj->n; i++) active += alive(jj->procs[i]);
    switch (JobInformationClass) {
    case JobObjectBasicAccountingInformation:
    case JobObjectBasicAndIoAccountingInformation: {
        /* times stay 0: 4 x LARGE_INTEGER, then PageFaults, Total, Active, Terminated */
        ULONG v[4] = { 0, jj->total, active, jj->terminated };
        memcpy(buf + 32, v, sizeof v);
        len = JobInformationClass == JobObjectBasicAccountingInformation ? 48 : 48 + 48;
        break;
    }
    case JobObjectBasicLimitInformation:
        memcpy(buf, jj->limits, 64);
        len = 64;
        break;
    case JobObjectExtendedLimitInformation:
        memcpy(buf, jj->limits, 144);
        len = 144;
        break;
    case JobObjectBasicUIRestrictions:
        memcpy(buf, &jj->ui, 4);
        len = 4;
        break;
    case JobObjectBasicProcessIdList: {
        /* NumberOfAssignedProcesses, NumberOfProcessIdsInList, then ULONG_PTR ids */
        ULONG n = 0, cap = JobInformationLength >= 8 ? (JobInformationLength - 8) / 8 : 0;
        ULONG_PTR *ids = (ULONG_PTR *)((uint8_t *)JobInformation + 8);
        if (JobInformationLength < 8) { st = STATUS_INFO_LENGTH_MISMATCH; break; }
        for (size_t i = 0; i < jj->n; i++) {
            if (!alive(jj->procs[i])) continue;
            if (n < cap) ids[n] = (ULONG_PTR)jj->procs[i]->u.process.pid;
            n++;
        }
        ULONG hdr[2] = { n, n < cap ? n : cap };
        memcpy(JobInformation, hdr, 8);
        if (ReturnLength) *ReturnLength = 8 + hdr[1] * 8;
        if (n > cap) st = STATUS_BUFFER_OVERFLOW;
        len = 0;
        break;
    }
    default:
        st = STATUS_INVALID_INFO_CLASS;
        break;
    }
    pthread_mutex_unlock(&job_lock);
    wb_obj_release(j);
    if (!NT_SUCCESS(st) || !len) return st;
    if (JobInformationLength < len) return STATUS_INFO_LENGTH_MISMATCH;
    memcpy(JobInformation, buf, len);
    if (ReturnLength) *ReturnLength = len;
    return STATUS_SUCCESS;
}

NTSTATUS wb_NtSetInformationJobObject(HANDLE JobHandle, ULONG JobInformationClass, PVOID JobInformation,
                                      ULONG JobInformationLength)
{
    NTSTATUS st;
    wb_object *j = wb_handle_ref(JobHandle, WB_OBJ_JOB, &st);
    if (!j) return st;
    struct wb_job *jj = j->u.job;
    st = STATUS_SUCCESS;
    pthread_mutex_lock(&job_lock);
    switch (JobInformationClass) {
    case JobObjectBasicLimitInformation:
        if (JobInformationLength < 64) { st = STATUS_INFO_LENGTH_MISMATCH; break; }
        memcpy(jj->limits, JobInformation, 64);
        break;
    case JobObjectExtendedLimitInformation:
        if (JobInformationLength < 144) { st = STATUS_INFO_LENGTH_MISMATCH; break; }
        memcpy(jj->limits, JobInformation, 144);
        break;
    case JobObjectBasicUIRestrictions:
        if (JobInformationLength < 4) { st = STATUS_INFO_LENGTH_MISMATCH; break; }
        memcpy(&jj->ui, JobInformation, 4);
        break;
    case JobObjectAssociateCompletionPortInformation: {
        if (JobInformationLength < 16) { st = STATUS_INFO_LENGTH_MISMATCH; break; }
        PVOID key;
        HANDLE port;
        memcpy(&key, JobInformation, 8);
        memcpy(&port, (uint8_t *)JobInformation + 8, 8);
        wb_object *po = wb_handle_ref(port, WB_OBJ_IOCP, &st);
        if (!po) break;
        if (jj->port) wb_obj_release(jj->port);
        jj->port = po;
        jj->key = (ULONG_PTR)key;
        break;
    }
    case JobObjectCpuRateControlInformation:
    case JobObjectNotificationLimitInformation:
    case JobObjectLimitViolationInformation:
        break;                                      /* accepted, not enforced */
    default:
        st = STATUS_INVALID_INFO_CLASS;
        break;
    }
    pthread_mutex_unlock(&job_lock);
    wb_obj_release(j);
    return st;
}
