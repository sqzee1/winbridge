/* inherit.c - handle inheritance between WinBridge processes.
 *
 * CreateProcess with bInheritHandles gives the child every handle marked
 * inheritable (OBJ_INHERIT, SetHandleInformation, DuplicateHandle), or
 * the inheritable ones of PROC_THREAD_ATTRIBUTE_HANDLE_LIST, at the same
 * handle values. The creator writes one record per handle after the
 * environment in the startup memfd (process.c):
 *
 *   fd-backed objects    files, directories, anonymous pipes, pipe ends,
 *                        unnamed sections: a copy of the fd at >= 103 that
 *                        the child keeps across exec
 *   wbserver objects     named events/mutants/semaphores/sections and
 *                        named pipe instances: the creator takes one more
 *                        reference with WBS_GIVE and passes the token; the
 *                        child claims it with WBS_TAKE
 *   unnamed sync objects moved to the wbserver first (wb_sync_share), so
 *                        both processes see one state
 *   processes            the pid; the child watches it through a pidfd
 *
 * Threads, sockets, registry keys, completion ports, timers and image
 * sections are not inherited yet (the child sees an invalid handle).
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define _GNU_SOURCE
#include "wbcore.h"
#include "server.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define INHERIT_FD_MIN 103          /* above WB_STARTUP_FD/WB_STATUS_FD/WB_RESUME_FD (100-102) */

typedef struct {
    uint64_t handle;
    uint32_t type;                  /* wb_obj_type */
    uint32_t hflags;                /* WB_HANDLE_* in the child */
    int32_t  fd;                    /* -1: none */
    uint32_t extra_len;             /* bytes after the record: path (UTF-8) or pipe name (UTF-16) */
    uint64_t token;                 /* WBS_TAKE token, 0: none */
    int64_t  a, b;                  /* type-specific */
} rec;

/* file a: bit layout */
#define F_NPIPE(a)   ((int)((a) & 0xFF))
#define F_MSGTYPE    0x100
#define F_MSGREAD    0x200
#define F_DIR        0x400
#define F_PIPE       0x800
#define F_APPEND     0x1000
#define F_CONNECTED  0x2000
#define F_PNAME      0x4000         /* extra is the pipe name, not a path */

typedef struct { uint8_t *p; size_t len, cap; } buf;

static int put(buf *b, const void *d, size_t n)
{
    if (b->len + n > b->cap) {
        size_t nc = b->cap ? b->cap * 2 : 1024;
        while (nc < b->len + n) nc *= 2;
        uint8_t *q = realloc(b->p, nc);
        if (!q) return -1;
        b->p = q;
        b->cap = nc;
    }
    memcpy(b->p + b->len, d, n);
    b->len += n;
    return 0;
}

static int add_fd(wb_inherit_set *set, int fd)
{
    int *n = realloc(set->fds, (set->nfds + 1) * sizeof *n);
    if (!n) return -1;
    set->fds = n;
    int d = fcntl(fd, F_DUPFD_CLOEXEC, INHERIT_FD_MIN);
    if (d < 0) return -1;
    set->fds[set->nfds++] = d;
    return d;
}

static uint64_t give(int32_t sid)
{
    wbs_req rq;
    wbs_rsp rs;
    memset(&rq, 0, sizeof rq);
    rq.op = WBS_GIVE;
    rq.ids[0] = sid;
    return NT_SUCCESS(wbs_call(&rq, -1, &rs, NULL)) ? (uint64_t)rs.value : 0;
}

/* one record for o, or 0 with nothing written when the type does not travel */
static int describe(wb_object *o, rec *r, const void **extra, wb_inherit_set *set)
{
    *extra = NULL;
    switch (o->type) {
    case WB_OBJ_FILE: {
        if (o->u.file.sock || o->u.file.fd < 0) return 0;
        r->a = o->u.file.npipe | (o->u.file.msg_type ? F_MSGTYPE : 0) | (o->u.file.msg_read ? F_MSGREAD : 0) |
               (o->u.file.is_dir ? F_DIR : 0) | (o->u.file.is_pipe ? F_PIPE : 0) | (o->u.file.append ? F_APPEND : 0) |
               (o->u.file.connected ? F_CONNECTED : 0);
        if (o->u.file.pname) {
            r->a |= F_PNAME;
            *extra = o->u.file.pname;
            r->extra_len = o->u.file.pname_len * sizeof(WCHAR);
        } else if (o->u.file.path) {
            *extra = o->u.file.path;
            r->extra_len = (uint32_t)strlen(o->u.file.path);
        }
        if (o->sid > 0 && !(r->token = give(o->sid))) return 0;
        if ((r->fd = add_fd(set, o->u.file.fd)) < 0) return 0;
        return 1;
    }
    case WB_OBJ_EVENT:
    case WB_OBJ_MUTANT:
    case WB_OBJ_SEMAPHORE:
        if (o->sid <= 0 && !NT_SUCCESS(wb_sync_share(o))) return 0;
        return (r->token = give(o->sid)) != 0;
    case WB_OBJ_SECTION:
        if (o->u.section.file) return 0;                 /* image sections */
        r->a = o->u.section.size;
        r->b = o->u.section.prot;
        if (o->sid > 0) return (r->token = give(o->sid)) != 0;   /* the server hands the memory out */
        return (r->fd = add_fd(set, o->u.section.fd)) >= 0;
    case WB_OBJ_PROCESS:
        r->a = o->u.process.self ? getpid() : o->u.process.pid;
        if (r->a == getpid()) set->gives_self = 1;
        return 1;
    default:
        return 0;
    }
}

NTSTATUS wb_inherit_prepare(const HANDLE *list, size_t nlist, wb_inherit_set *set)
{
    memset(set, 0, sizeof *set);
    HANDLE *hs;
    wb_object **os;
    size_t n = wb_handle_inheritable(list, nlist, &hs, &os);
    buf b = { NULL, 0, 0 };
    NTSTATUS st = STATUS_SUCCESS;
    for (size_t i = 0; i < n; i++) {
        rec r;
        memset(&r, 0, sizeof r);
        r.handle = (uint64_t)(uintptr_t)hs[i];
        r.type = os[i]->type;
        r.hflags = WB_HANDLE_INHERIT;
        r.fd = -1;
        const void *extra;
        if (describe(os[i], &r, &extra, set) &&
            (put(&b, &r, sizeof r) < 0 || (r.extra_len && put(&b, extra, r.extra_len) < 0)))
            st = STATUS_NO_MEMORY;
        wb_obj_release(os[i]);
    }
    free(hs);
    free(os);
    set->blob = b.p;
    set->blob_len = b.len;
    if (!NT_SUCCESS(st)) wb_inherit_free(set);
    return st;
}

void wb_inherit_free(wb_inherit_set *set)
{
    for (size_t i = 0; i < set->nfds; i++) close(set->fds[i]);
    free(set->fds);
    free(set->blob);
    memset(set, 0, sizeof *set);
}

/* ------------------------------------------------------------------ */
/* child side                                                          */

static int32_t take(uint64_t token, wbs_rsp *rs, int *fd)
{
    wbs_req rq;
    memset(&rq, 0, sizeof rq);
    rq.op = WBS_TAKE;
    rq.a = (int64_t)token;
    return NT_SUCCESS(wbs_call(&rq, -1, rs, fd)) ? rs->id : 0;
}

static wb_object *rebuild(const rec *r, const uint8_t *extra)
{
    wbs_rsp rs;
    int sfd = -1;
    int32_t sid = 0;
    if (r->token && !(sid = take(r->token, &rs, &sfd))) return NULL;

    wb_object *o = NULL;
    switch (r->type) {
    case WB_OBJ_FILE:
        if (!(o = wb_obj_new(WB_OBJ_FILE))) break;
        o->u.file.fd = r->fd;
        o->u.file.owns_fd = 1;
        o->u.file.npipe = F_NPIPE(r->a);
        o->u.file.msg_type = (r->a & F_MSGTYPE) != 0;
        o->u.file.msg_read = (r->a & F_MSGREAD) != 0;
        o->u.file.is_dir = (r->a & F_DIR) != 0;
        o->u.file.is_pipe = (r->a & F_PIPE) != 0;
        o->u.file.append = (r->a & F_APPEND) != 0;
        o->u.file.connected = (r->a & F_CONNECTED) != 0;
        if (r->extra_len && (r->a & F_PNAME)) {
            if ((o->u.file.pname = malloc(r->extra_len))) {
                memcpy(o->u.file.pname, extra, r->extra_len);
                o->u.file.pname_len = r->extra_len / sizeof(WCHAR);
            }
        } else if (r->extra_len && (o->u.file.path = malloc(r->extra_len + 1))) {
            memcpy(o->u.file.path, extra, r->extra_len);
            o->u.file.path[r->extra_len] = 0;
        }
        break;
    case WB_OBJ_EVENT:
    case WB_OBJ_MUTANT:
    case WB_OBJ_SEMAPHORE:
        o = wb_obj_new((wb_obj_type)r->type);
        break;
    case WB_OBJ_SECTION:
        if (!(o = wb_obj_new(WB_OBJ_SECTION))) break;
        o->u.section.fd = sid ? sfd : r->fd;
        o->u.section.size = sid ? rs.value : r->a;
        o->u.section.prot = (ULONG)(sid ? rs.value2 : r->b);
        sfd = -1;
        break;
    case WB_OBJ_PROCESS:
        o = wb_process_from_pid((int)r->a);
        break;
    default:
        break;
    }
    if (sfd >= 0) close(sfd);
    if (!o) {
        if (sid) wbs_close(sid);
        return NULL;
    }
    o->sid = sid;
    return o;
}

void wb_child_install_handles(void)
{
    if (!wb_startup || !wb_startup->handles) return;
    const uint8_t *p = wb_startup->handles, *end = p + wb_startup->handles_bytes;
    int debug = getenv("WB_DEBUG") != NULL;
    while ((size_t)(end - p) >= sizeof(rec)) {
        rec r;
        memcpy(&r, p, sizeof r);
        p += sizeof r;
        if (r.extra_len > (size_t)(end - p)) break;
        const uint8_t *extra = p;
        p += r.extra_len;
        if (r.fd >= 0) fcntl(r.fd, F_SETFD, FD_CLOEXEC);    /* ours now; grandchildren get their own copy */
        wb_object *o = rebuild(&r, extra);
        if (!o) {
            if (r.fd >= 0) close(r.fd);
            if (debug) fprintf(stderr, "winbridge: inherited handle %#llx (type %u) lost\n",
                               (unsigned long long)r.handle, r.type);
            continue;
        }
        NTSTATUS st = wb_handle_alloc_at(o, (HANDLE)(uintptr_t)r.handle, r.hflags);
        if (debug) fprintf(stderr, "winbridge: inherited handle %#llx type %u: %#x\n",
                           (unsigned long long)r.handle, r.type, (unsigned)st);
        wb_obj_release(o);                       /* the table holds it (or nobody: freed) */
    }
    free(wb_startup->handles);
    wb_startup->handles = NULL;
    wb_startup->handles_bytes = 0;
}
