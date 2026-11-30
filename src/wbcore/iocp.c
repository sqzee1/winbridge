/* iocp.c - I/O completion ports and the common end of an asynchronous I/O.
 *
 * A port is a FIFO of packets {key, ApcContext, status, information} under
 * the dispatcher lock; it is signaled while the queue is not empty, so it
 * can also be waited on like on Windows. Files are bound to a port with
 * NtSetInformationFile(FileCompletionInformation); an I/O on such a file
 * with a non-NULL ApcContext (kernel32 passes the OVERLAPPED, or NULL when
 * the low bit of hEvent is set) queues a packet when it finishes.
 *
 * Threads blocked in NtRemoveIoCompletion share the global dispatcher
 * condition: correct, not the LIFO wake-up order of Windows, and every post
 * wakes every waiter, which then re-checks.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "wbcore.h"

#include <errno.h>
#include <stdlib.h>

struct wb_iocp_pkt {
    struct wb_iocp_pkt *next;
    ULONG_PTR key, ctx;
    NTSTATUS  status;
    ULONG_PTR info;
};

typedef struct {                 /* FILE_IO_COMPLETION_INFORMATION */
    ULONG_PTR       KeyContext;
    ULONG_PTR       ApcContext;
    IO_STATUS_BLOCK IoStatusBlock;
} file_io_completion_info;

#define IS_ERROR(st) (((uint32_t)(st) >> 30) == 3)

void wb_iocp_post(wb_object *port, ULONG_PTR key, ULONG_PTR ctx, NTSTATUS st, ULONG_PTR info)
{
    struct wb_iocp_pkt *p = malloc(sizeof *p);
    if (!p) return;
    p->next = NULL;
    p->key = key;
    p->ctx = ctx;
    p->status = st;
    p->info = info;
    pthread_mutex_lock(&wb_disp_lock);
    if (port->u.iocp.tail) port->u.iocp.tail->next = p;
    else port->u.iocp.head = p;
    port->u.iocp.tail = p;
    port->u.iocp.count++;
    wb_disp_wake_all();
    pthread_mutex_unlock(&wb_disp_lock);
}

void wb_iocp_destroy(wb_object *port)
{
    struct wb_iocp_pkt *p = port->u.iocp.head;
    while (p) {
        struct wb_iocp_pkt *n = p->next;
        free(p);
        p = n;
    }
    port->u.iocp.head = port->u.iocp.tail = NULL;
    port->u.iocp.count = 0;
}

void wb_io_complete(wb_object *file, IO_STATUS_BLOCK *iosb, wb_object *event, PVOID apc_ctx,
                    NTSTATUS st, ULONG_PTR info, int synchronous)
{
    /* a failure returned by the call itself completes nothing */
    if (synchronous && IS_ERROR(st)) {
        if (iosb) { iosb->Information = info; __atomic_store_n(&iosb->u.Status, st, __ATOMIC_RELEASE); }
        return;
    }
    if (iosb) {
        iosb->Information = info;
        __atomic_store_n(&iosb->u.Status, st, __ATOMIC_RELEASE);   /* Status last: callers poll Internal */
    }
    if (event) wb_event_set_obj(event);
    if (file && file->type == WB_OBJ_FILE && file->u.file.cport && apc_ctx &&
        !(synchronous && (file->u.file.cflags & 1)))             /* FILE_SKIP_COMPLETION_PORT_ON_SUCCESS */
        wb_iocp_post(file->u.file.cport, file->u.file.ckey, (ULONG_PTR)apc_ctx, st, info);
}

NTSTATUS wb_NtCreateIoCompletion(PHANDLE IoCompletionHandle, ACCESS_MASK DesiredAccess,
                                 POBJECT_ATTRIBUTES ObjectAttributes, ULONG NumberOfConcurrentThreads)
{
    (void)DesiredAccess; (void)NumberOfConcurrentThreads;
    if (!IoCompletionHandle) return STATUS_ACCESS_VIOLATION;
    if (ObjectAttributes && ObjectAttributes->ObjectName && ObjectAttributes->ObjectName->Length)
        return STATUS_NOT_SUPPORTED;                              /* named ports: nobody uses them */
    wb_object *o = wb_obj_new(WB_OBJ_IOCP);
    if (!o) return STATUS_NO_MEMORY;
    NTSTATUS st = wb_handle_alloc(o, IoCompletionHandle);
    wb_obj_release(o);
    return st;
}

NTSTATUS wb_NtSetIoCompletion(HANDLE IoCompletionHandle, ULONG_PTR KeyContext, ULONG_PTR ApcContext,
                              NTSTATUS IoStatus, ULONG_PTR IoStatusInformation)
{
    NTSTATUS st;
    wb_object *o = wb_handle_ref(IoCompletionHandle, WB_OBJ_IOCP, &st);
    if (!o) return st;
    wb_iocp_post(o, KeyContext, ApcContext, IoStatus, IoStatusInformation);
    wb_obj_release(o);
    return STATUS_SUCCESS;
}

/* take up to max packets, waiting until the first one or the deadline */
static NTSTATUS remove_packets(HANDLE h, file_io_completion_info *out, ULONG max, ULONG *got,
                               PLARGE_INTEGER timeout)
{
    NTSTATUS st;
    wb_object *o = wb_handle_ref(h, WB_OBJ_IOCP, &st);
    if (!o) return st;
    struct timespec deadline;
    int has_deadline = wb_timeout_deadline(timeout, &deadline);
    ULONG n = 0;

    pthread_mutex_lock(&wb_disp_lock);
    for (;;) {
        while (n < max && o->u.iocp.head) {
            struct wb_iocp_pkt *p = o->u.iocp.head;
            o->u.iocp.head = p->next;
            if (!p->next) o->u.iocp.tail = NULL;
            o->u.iocp.count--;
            out[n].KeyContext = p->key;
            out[n].ApcContext = p->ctx;
            out[n].IoStatusBlock.u.Status = p->status;
            out[n].IoStatusBlock.Information = p->info;
            n++;
            free(p);
        }
        if (n) { st = STATUS_SUCCESS; break; }
        if (wb_disp_wait_until(has_deadline ? &deadline : NULL) == ETIMEDOUT) {
            st = o->u.iocp.head ? STATUS_SUCCESS : STATUS_TIMEOUT;
            if (st == STATUS_SUCCESS) continue;
            break;
        }
    }
    pthread_mutex_unlock(&wb_disp_lock);
    wb_obj_release(o);
    *got = n;
    return st;
}

NTSTATUS wb_NtRemoveIoCompletion(HANDLE IoCompletionHandle, PULONG_PTR KeyContext, PULONG_PTR ApcContext,
                                 PIO_STATUS_BLOCK IoStatusBlock, PLARGE_INTEGER Timeout)
{
    if (!KeyContext || !ApcContext || !IoStatusBlock) return STATUS_ACCESS_VIOLATION;
    file_io_completion_info info;
    ULONG got = 0;
    NTSTATUS st = remove_packets(IoCompletionHandle, &info, 1, &got, Timeout);
    if (st != STATUS_SUCCESS) return st;
    *KeyContext = info.KeyContext;
    *ApcContext = info.ApcContext;
    *IoStatusBlock = info.IoStatusBlock;
    return STATUS_SUCCESS;
}

NTSTATUS wb_NtRemoveIoCompletionEx(HANDLE IoCompletionHandle, PVOID Information, ULONG Count, PULONG Removed,
                                   PLARGE_INTEGER Timeout, BOOLEAN Alertable)
{
    (void)Alertable;                                  /* no user APCs yet */
    if (!Information || !Removed) return STATUS_ACCESS_VIOLATION;
    if (!Count) return STATUS_INVALID_PARAMETER;
    ULONG got = 0;
    NTSTATUS st = remove_packets(IoCompletionHandle, Information, Count, &got, Timeout);
    *Removed = got;
    return st;
}
