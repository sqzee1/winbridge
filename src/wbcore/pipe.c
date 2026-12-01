/* pipe.c - named pipes (\\.\pipe\name = \??\pipe\name = \Device\NamedPipe\name).
 *
 * The wbserver keeps the namespace. Each instance is a Unix socketpair:
 * SOCK_STREAM for byte pipes, SOCK_SEQPACKET for message pipes (message
 * boundaries for free). The pipe server holds one end; the wbserver holds
 * the other until a client opens the name and receives it. From then on
 * the two processes talk directly through the socket.
 *
 *   NtCreateNamedPipeFile   WBS_PIPE_CREATE  (instance id = sid of the handle)
 *   NtCreateFile(\??\pipe\) WBS_PIPE_OPEN    (busy: STATUS_PIPE_NOT_AVAILABLE)
 *   FSCTL_PIPE_LISTEN       futex on the instance's generation word until
 *                           a client connects (STATUS_PIPE_CONNECTED if one already did)
 *   FSCTL_PIPE_DISCONNECT   WBS_PIPE_DISCONNECT: a fresh socketpair, same fd number
 *   FSCTL_PIPE_WAIT         polls WBS_PIPE_PEEK (on a handle to \??\pipe\ itself)
 *   FSCTL_PIPE_PEEK         FIONREAD / MSG_PEEK
 *
 * A message longer than the read buffer is kept in the handle and handed
 * out by the next reads; in message read mode the partial read returns
 * STATUS_BUFFER_OVERFLOW (ERROR_MORE_DATA), like Windows.
 *
 * Not yet: overlapped I/O and completion ports, PIPE_NOWAIT, quotas,
 * impersonation, FSCTL_PIPE_TRANSCEIVE (kernel32 writes then reads).
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define _GNU_SOURCE
#include "wbcore.h"
#include "server.h"
#include "wb/fileinfo.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <linux/futex.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <unistd.h>

#define FSCTL_PIPE_DISCONNECT 0x00110004
#define FSCTL_PIPE_LISTEN     0x00110008
#define FSCTL_PIPE_PEEK       0x0011400C
#define FSCTL_PIPE_WAIT       0x00110018

#define FILE_PIPE_MESSAGE_TYPE 1
#define FILE_PIPE_MESSAGE_MODE 1
#define FILE_PIPE_CONNECTED_STATE 3
#define FILE_CREATE_ 2

#define STATUS_PIPE_CONNECTED   ((NTSTATUS)0xC00000B2)
#define STATUS_PIPE_LISTENING   ((NTSTATUS)0xC00000B3)
#define STATUS_IO_TIMEOUT       ((NTSTATUS)0xC00000B5)
#define STATUS_ILLEGAL_FUNCTION ((NTSTATUS)0xC00000AF)
#define FilePipeInformation_    23

enum { NP_SERVER = 1, NP_CLIENT, NP_ROOT };

/* \??\pipe\NAME or \Device\NamedPipe\NAME -> NAME (upper case: pipe names
 * are case insensitive). Returns 0 if not a pipe path, 1 + *len (0 = root). */
static int pipe_name(const OBJECT_ATTRIBUTES *oa, WCHAR *out, uint32_t *len)
{
    if (!oa || !oa->ObjectName || oa->RootDirectory) return 0;
    const WCHAR *s = oa->ObjectName->Buffer;
    uint32_t n = oa->ObjectName->Length / sizeof(WCHAR);
    static const char *const prefixes[] = { "\\??\\pipe", "\\Device\\NamedPipe" };
    for (int k = 0; k < 2; k++) {
        const char *p = prefixes[k];
        uint32_t i = 0;
        for (; p[i] && i < n; i++) {
            WCHAR c = s[i] >= 'a' && s[i] <= 'z' ? s[i] - 32 : s[i];
            char d = p[i] >= 'a' && p[i] <= 'z' ? p[i] - 32 : p[i];
            if (c != (WCHAR)d) break;
        }
        if (p[i]) continue;
        if (i < n && s[i] != '\\') continue;     /* \??\pipeX is a file */
        if (i < n) i++;
        uint32_t m = n - i;
        if (m > WBS_NAME_MAX) return -1;
        for (uint32_t j = 0; j < m; j++) out[j] = s[i + j] >= 'a' && s[i + j] <= 'z' ? s[i + j] - 32 : s[i + j];
        *len = m;
        return 1;
    }
    return 0;
}

/* the name as the caller spelled it (pipe_name upper-cases): the last len chars */
static const WCHAR *orig_name(const OBJECT_ATTRIBUTES *oa, uint32_t len)
{
    return oa->ObjectName->Buffer + oa->ObjectName->Length / sizeof(WCHAR) - len;
}

int wb_pipe_is_path(const OBJECT_ATTRIBUTES *oa)
{
    WCHAR tmp[WBS_NAME_MAX];
    uint32_t len;
    return pipe_name(oa, tmp, &len) != 0;
}

static NTSTATUS new_handle(int fd, int kind, int msg_type, int msg_read, int32_t sid,
                           const WCHAR *name, uint32_t name_len, PHANDLE out)
{
    wb_object *o = wb_obj_new(WB_OBJ_FILE);
    WCHAR *pn = name_len ? malloc(name_len * sizeof(WCHAR)) : NULL;
    if (!o || (name_len && !pn)) {
        free(o); free(pn);
        if (fd >= 0) close(fd);
        if (sid > 0) wbs_close(sid);
        return STATUS_NO_MEMORY;
    }
    if (pn) memcpy(pn, name, name_len * sizeof(WCHAR));
    o->u.file.pname = pn;
    o->u.file.pname_len = name_len;
    o->u.file.fd = fd;
    o->u.file.owns_fd = fd >= 0;
    o->u.file.is_pipe = 1;
    o->u.file.npipe = kind;
    o->u.file.msg_type = msg_type;
    o->u.file.msg_read = msg_read;
    o->sid = sid;
    NTSTATUS st = wb_handle_alloc(o, out);
    wb_obj_release(o);
    return st;
}

NTSTATUS wb_pipe_open(PHANDLE out, const OBJECT_ATTRIBUTES *oa, PIO_STATUS_BLOCK iosb)
{
    wbs_req rq;
    memset(&rq, 0, sizeof rq);
    int r = pipe_name(oa, rq.name, &rq.name_len);
    if (r < 0) return STATUS_OBJECT_NAME_INVALID;
    NTSTATUS st;
    if (rq.name_len == 0) {
        st = new_handle(-1, NP_ROOT, 0, 0, 0, NULL, 0, out);          /* \??\pipe\ itself: for FSCTL_PIPE_WAIT */
    } else {
        wbs_rsp rs;
        int fd = -1;
        rq.op = WBS_PIPE_OPEN;
        st = wbs_call(&rq, -1, &rs, &fd);
        if (!NT_SUCCESS(st)) return st;
        if (fd < 0) return STATUS_UNSUCCESSFUL;
        /* clients start in byte read mode (SetNamedPipeHandleState changes it) */
        st = new_handle(fd, NP_CLIENT, (rs.value & WBS_PIPE_MESSAGE) != 0, 0, 0, orig_name(oa, rq.name_len), rq.name_len, out);
    }
    if (NT_SUCCESS(st)) { iosb->u.Status = STATUS_SUCCESS; iosb->Information = FILE_OPENED; }
    return st;
}

NTSTATUS wb_NtCreateNamedPipeFile(PHANDLE FileHandle, ULONG DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes,
                                  PIO_STATUS_BLOCK IoStatusBlock, ULONG ShareAccess, ULONG CreateDisposition,
                                  ULONG CreateOptions, ULONG NamedPipeType, ULONG ReadMode, ULONG CompletionMode,
                                  ULONG MaximumInstances, ULONG InboundQuota, ULONG OutboundQuota,
                                  PLARGE_INTEGER DefaultTimeout)
{
    (void)DesiredAccess; (void)ShareAccess; (void)CreateOptions; (void)CompletionMode;
    (void)InboundQuota; (void)OutboundQuota; (void)DefaultTimeout;
    if (!FileHandle || !IoStatusBlock) return STATUS_ACCESS_VIOLATION;
    if (ReadMode == FILE_PIPE_MESSAGE_MODE && NamedPipeType != FILE_PIPE_MESSAGE_TYPE) return STATUS_INVALID_PARAMETER;

    wbs_req rq;
    wbs_rsp rs;
    memset(&rq, 0, sizeof rq);
    int r = pipe_name(ObjectAttributes, rq.name, &rq.name_len);
    if (r <= 0 || rq.name_len == 0) return STATUS_OBJECT_NAME_INVALID;
    rq.op = WBS_PIPE_CREATE;
    rq.a = (NamedPipeType == FILE_PIPE_MESSAGE_TYPE ? WBS_PIPE_MESSAGE : 0) |
           (CreateDisposition == FILE_CREATE_ ? WBS_PIPE_FIRST : 0);
    rq.b = MaximumInstances == 0xFFFFFFFF ? 0 : MaximumInstances;
    int fd = -1;
    NTSTATUS st = wbs_call(&rq, -1, &rs, &fd);
    if (!NT_SUCCESS(st)) return st;
    if (fd < 0) { wbs_close(rs.id); return STATUS_UNSUCCESSFUL; }
    st = new_handle(fd, NP_SERVER, NamedPipeType == FILE_PIPE_MESSAGE_TYPE, ReadMode == FILE_PIPE_MESSAGE_MODE, rs.id,
                    orig_name(ObjectAttributes, rq.name_len), rq.name_len, FileHandle);
    wb_handle_apply_oa(st, FileHandle, ObjectAttributes);
    if (NT_SUCCESS(st)) { IoStatusBlock->u.Status = STATUS_SUCCESS; IoStatusBlock->Information = FILE_CREATED; }
    return st;
}

/* ---- I/O ---- */

static void drop_rem(wb_object *o)
{
    free(o->u.file.rem);
    o->u.file.rem = NULL;
    o->u.file.rem_len = o->u.file.rem_off = 0;
}

/* server end: is a client there yet? */
static NTSTATUS check_connected(wb_object *o)
{
    if (o->u.file.npipe != NP_SERVER || o->u.file.connected) return STATUS_SUCCESS;
    wbs_req rq;
    wbs_rsp rs;
    memset(&rq, 0, sizeof rq);
    rq.op = WBS_PIPE_LISTEN;
    rq.ids[0] = o->sid;
    NTSTATUS st = wbs_call(&rq, -1, &rs, NULL);
    if (!NT_SUCCESS(st)) return st;
    if (!rs.index) return STATUS_PIPE_LISTENING;
    o->u.file.connected = 1;
    return STATUS_SUCCESS;
}

NTSTATUS wb_pipe_io(wb_object *o, void *buf, size_t len, int is_write, size_t *done)
{
    *done = 0;
    if (o->u.file.npipe == NP_ROOT) return STATUS_INVALID_DEVICE_REQUEST;
    NTSTATUS st = check_connected(o);
    if (!NT_SUCCESS(st)) return st;
    int fd = o->u.file.fd;

    if (is_write) {
        size_t off = 0;
        do {
            ssize_t n = send(fd, (char *)buf + off, len - off, MSG_NOSIGNAL);
            if (n < 0) { if (errno == EINTR) continue; return wb_errno_to_status(errno); }
            off += (size_t)n;
        } while (off < len && !o->u.file.msg_type);   /* a message goes out whole */
        *done = off;
        return STATUS_SUCCESS;
    }

    if (!o->u.file.msg_type) {
        ssize_t n;
        while ((n = recv(fd, buf, len, 0)) < 0 && errno == EINTR) {}
        if (n < 0) return wb_errno_to_status(errno);
        if (n == 0) return STATUS_PIPE_BROKEN;
        *done = (size_t)n;
        return STATUS_SUCCESS;
    }

    if (!o->u.file.rem) {
        ssize_t sz;
        while ((sz = recv(fd, NULL, 0, MSG_PEEK | MSG_TRUNC)) < 0 && errno == EINTR) {}
        if (sz < 0) return wb_errno_to_status(errno);
        if (sz == 0) return STATUS_PIPE_BROKEN;        /* peer closed (empty messages are not supported) */
        if ((size_t)sz <= len) {
            ssize_t n = recv(fd, buf, len, 0);
            if (n < 0) return wb_errno_to_status(errno);
            *done = (size_t)n;
            return STATUS_SUCCESS;
        }
        char *m = malloc((size_t)sz);
        if (!m) return STATUS_NO_MEMORY;
        ssize_t n = recv(fd, m, (size_t)sz, 0);
        if (n < 0) { free(m); return wb_errno_to_status(errno); }
        o->u.file.rem = m;
        o->u.file.rem_len = (size_t)n;
        o->u.file.rem_off = 0;
    }
    size_t left = o->u.file.rem_len - o->u.file.rem_off;
    size_t take = left < len ? left : len;
    memcpy(buf, o->u.file.rem + o->u.file.rem_off, take);
    o->u.file.rem_off += take;
    *done = take;
    if (o->u.file.rem_off < o->u.file.rem_len)
        return o->u.file.msg_read ? STATUS_BUFFER_OVERFLOW : STATUS_SUCCESS;
    drop_rem(o);
    return STATUS_SUCCESS;
}

NTSTATUS wb_pipe_set_info(wb_object *o, const void *info, ULONG len, ULONG cls)
{
    if (cls != FilePipeInformation_ || !o->u.file.npipe || o->u.file.npipe == NP_ROOT) return STATUS_INVALID_PARAMETER;
    if (len < 8) return STATUS_INFO_LENGTH_MISMATCH;
    ULONG mode;
    memcpy(&mode, info, 4);                           /* FILE_PIPE_INFORMATION { ReadMode, CompletionMode } */
    if (mode == FILE_PIPE_MESSAGE_MODE && !o->u.file.msg_type) return STATUS_INVALID_PARAMETER;
    o->u.file.msg_read = mode == FILE_PIPE_MESSAGE_MODE;
    return STATUS_SUCCESS;
}

/* ---- FSCTLs ---- */

static NTSTATUS listen_pipe(wb_object *o)
{
    if (o->u.file.connected) return STATUS_PIPE_CONNECTED;
    volatile uint32_t *gen = NULL;
    for (int first = 1;; first = 0) {
        uint32_t g = gen ? *gen : 0;
        NTSTATUS st = check_connected(o);
        if (NT_SUCCESS(st)) return first ? STATUS_PIPE_CONNECTED : STATUS_SUCCESS;
        if (st != STATUS_PIPE_LISTENING) return st;
        if (!gen) { gen = wbs_gen(o->sid); continue; }   /* connected now: the word is mapped */
        syscall(SYS_futex, gen, FUTEX_WAIT, g, NULL, NULL, 0);
    }
}

/* overlapped ConnectNamedPipe: a helper thread waits for the client and
 * completes the IOSB, the event and the completion port */
typedef struct { wb_object *o, *ev; IO_STATUS_BLOCK *iosb; PVOID apc_ctx; } listen_op;

static void *listen_thread(void *arg)
{
    listen_op *op = arg;
    NTSTATUS st = listen_pipe(op->o);
    if (st == STATUS_PIPE_CONNECTED) st = STATUS_SUCCESS;   /* connected while we waited */
    wb_io_complete(op->o, op->iosb, op->ev, op->apc_ctx, st, 0, 0);
    if (op->ev) wb_obj_release(op->ev);
    wb_obj_release(op->o);
    free(op);
    return NULL;
}

static NTSTATUS listen_async(wb_object *o, HANDLE event, PVOID apc_ctx, IO_STATUS_BLOCK *iosb)
{
    if (o->u.file.connected) return STATUS_PIPE_CONNECTED;
    NTSTATUS st = check_connected(o);
    if (NT_SUCCESS(st)) return STATUS_PIPE_CONNECTED;
    if (st != STATUS_PIPE_LISTENING) return st;
    listen_op *op = calloc(1, sizeof *op);
    if (!op) return STATUS_NO_MEMORY;
    if (event && !(op->ev = wb_handle_ref(event, WB_OBJ_EVENT, &st))) { free(op); return st; }
    if (event) wb_NtResetEvent(event, NULL);
    wb_obj_ref(o);
    op->o = o;
    op->iosb = iosb;
    op->apc_ctx = apc_ctx;
    iosb->u.Status = STATUS_PENDING;
    iosb->Information = 0;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&at, 64 * 1024);
    pthread_t t;
    int rc = pthread_create(&t, &at, listen_thread, op);
    pthread_attr_destroy(&at);
    if (rc) {
        if (op->ev) wb_obj_release(op->ev);
        wb_obj_release(o);
        free(op);
        return STATUS_NO_MEMORY;
    }
    return STATUS_PENDING;
}

static NTSTATUS disconnect_pipe(wb_object *o)
{
    wbs_req rq;
    wbs_rsp rs;
    memset(&rq, 0, sizeof rq);
    rq.op = WBS_PIPE_DISCONNECT;
    rq.ids[0] = o->sid;
    int fd = -1;
    NTSTATUS st = wbs_call(&rq, -1, &rs, &fd);
    if (!NT_SUCCESS(st)) return st;
    if (fd < 0) return STATUS_UNSUCCESSFUL;
    dup3(fd, o->u.file.fd, O_CLOEXEC);               /* keep the fd number: other threads may hold it */
    close(fd);
    drop_rem(o);
    o->u.file.connected = 0;
    return STATUS_SUCCESS;
}

typedef struct { LARGE_INTEGER Timeout; ULONG NameLength; BOOLEAN TimeoutSpecified; WCHAR Name[1]; } wait_buf;

static NTSTATUS wait_pipe(const void *in, ULONG inlen)
{
    if (!in || inlen < 16) return STATUS_INVALID_PARAMETER;
    const wait_buf *w = in;
    if (w->NameLength > inlen - 16 || w->NameLength / 2 > WBS_NAME_MAX || !w->NameLength) return STATUS_INVALID_PARAMETER;
    wbs_req rq;
    memset(&rq, 0, sizeof rq);
    rq.op = WBS_PIPE_PEEK;
    rq.name_len = w->NameLength / 2;
    const WCHAR *src = (const WCHAR *)((const char *)in + 16);
    for (uint32_t i = 0; i < rq.name_len; i++) rq.name[i] = src[i] >= 'a' && src[i] <= 'z' ? src[i] - 32 : src[i];

    LARGE_INTEGER t;
    t.QuadPart = w->TimeoutSpecified ? w->Timeout.QuadPart : -50 * 10000LL;   /* default: 50 ms */
    struct timespec deadline, now;
    int has_deadline = wb_timeout_deadline(&t, &deadline);
    for (;;) {
        wbs_rsp rs;
        NTSTATUS st = wbs_call(&rq, -1, &rs, NULL);
        if (!NT_SUCCESS(st)) return st;
        if (rs.index) return STATUS_SUCCESS;
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (has_deadline && (now.tv_sec > deadline.tv_sec ||
                             (now.tv_sec == deadline.tv_sec && now.tv_nsec >= deadline.tv_nsec)))
            return STATUS_IO_TIMEOUT;
        struct timespec step = { 0, 5 * 1000 * 1000 };
        nanosleep(&step, NULL);
    }
}

static NTSTATUS peek_pipe(wb_object *o, void *out, ULONG outlen, ULONG_PTR *info)
{
    if (!out || outlen < 16) return STATUS_BUFFER_TOO_SMALL;
    NTSTATUS st = check_connected(o);
    if (!NT_SUCCESS(st)) return st;
    int fd = o->u.file.fd;
    size_t rem = o->u.file.rem ? o->u.file.rem_len - o->u.file.rem_off : 0;
    int avail = 0;
    ioctl(fd, FIONREAD, &avail);
    ULONG msglen = 0, nmsgs = 0;
    if (o->u.file.msg_type) {
        if (rem) { msglen = (ULONG)rem; nmsgs = 1; }
        else {
            ssize_t sz = recv(fd, NULL, 0, MSG_PEEK | MSG_TRUNC | MSG_DONTWAIT);
            if (sz == 0) return STATUS_PIPE_BROKEN;
            if (sz > 0) { msglen = (ULONG)sz; nmsgs = 1; }
        }
    } else if (!avail && !rem) {
        char c;
        if (recv(fd, &c, 1, MSG_PEEK | MSG_DONTWAIT) == 0) return STATUS_PIPE_BROKEN;
    }
    ULONG hdr[4] = { FILE_PIPE_CONNECTED_STATE, (ULONG)(rem + (size_t)avail), nmsgs, msglen };
    memcpy(out, hdr, 16);
    size_t room = outlen - 16, copied = rem < room ? rem : room;
    if (copied) memcpy((char *)out + 16, o->u.file.rem + o->u.file.rem_off, copied);
    if (copied < room && !rem) {
        ssize_t n = recv(fd, (char *)out + 16, room, MSG_PEEK | MSG_DONTWAIT);
        if (n > 0) copied = (size_t)n;
    }
    *info = 16 + copied;
    return copied < (o->u.file.msg_type ? msglen : 0) ? STATUS_BUFFER_OVERFLOW : STATUS_SUCCESS;
}

NTSTATUS wb_NtFsControlFile(HANDLE FileHandle, HANDLE Event, PVOID ApcRoutine, PVOID ApcContext,
                            PIO_STATUS_BLOCK IoStatusBlock, ULONG FsControlCode, PVOID InputBuffer,
                            ULONG InputBufferLength, PVOID OutputBuffer, ULONG OutputBufferLength)
{
    (void)ApcContext;
    if (!IoStatusBlock) return STATUS_ACCESS_VIOLATION;
    if (ApcRoutine) return STATUS_NOT_IMPLEMENTED;
    NTSTATUS st;
    wb_object *o = wb_handle_ref(FileHandle, WB_OBJ_FILE, &st);
    if (!o) return st;
    ULONG_PTR info = 0;
    int kind = o->u.file.npipe;

    switch (FsControlCode) {
    case FSCTL_PIPE_LISTEN:
        if (kind != NP_SERVER) st = STATUS_ILLEGAL_FUNCTION;
        else if (Event || ApcContext) {                  /* overlapped: pend, complete from a thread */
            st = listen_async(o, Event, ApcContext, IoStatusBlock);
            if (st == STATUS_PENDING) { wb_obj_release(o); return st; }
        } else st = listen_pipe(o);
        break;
    case FSCTL_PIPE_DISCONNECT:
        st = kind == NP_SERVER ? disconnect_pipe(o) : STATUS_ILLEGAL_FUNCTION;
        break;
    case FSCTL_PIPE_WAIT:
        st = kind == NP_ROOT ? wait_pipe(InputBuffer, InputBufferLength) : STATUS_INVALID_PARAMETER;
        break;
    case FSCTL_PIPE_PEEK:
        st = kind == NP_SERVER || kind == NP_CLIENT ? peek_pipe(o, OutputBuffer, OutputBufferLength, &info)
                                                    : STATUS_INVALID_PARAMETER;
        break;
    default:
        st = STATUS_INVALID_DEVICE_REQUEST;
        break;
    }
    wb_obj_release(o);
    IoStatusBlock->u.Status = st;
    IoStatusBlock->Information = info;
    if (Event && NT_SUCCESS(st)) wb_NtSetEvent(Event, NULL);
    return st;
}
