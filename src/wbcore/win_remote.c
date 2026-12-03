/* win_remote.c - top-level pixels shared with other processes
 *
 * Chromium draws a window's frames in its GPU process: it gets the browser's
 * HWND over IPC and paints it through GetDC/BitBlt/ReleaseDC. On Windows that
 * works because win32k is one for the whole session; here each process owns
 * its windows, so the owner publishes its top-levels to the wbserver:
 *
 *  - HWND slot: every process with a display asks the wbserver for a slot,
 *    and its HWNDs carry it (WB_HWND_DESKTOP + 4 * (slot * MAX_WINDOWS + i)).
 *    An HWND that is not ours and has a slot belongs to another process.
 *  - Pixels: a top-level's bits sit in a memfd after a header page
 *    (struct wb_shared_hdr) and the memfd is published under the HWND. A
 *    resize publishes a new one and marks the old header stale.
 *  - Drawing: the other process maps the memfd and gets a wb_surface of its
 *    own over it, so gdi32 draws as into one of its windows. ReleaseDC
 *    (NtUserFlushSurface) adds the dirty rectangle to the header and writes
 *    the owner's eventfd; a thread of the owner presents.
 *
 * Only the software path is shared: GetWindowLong (style, ex-style), window
 * DCs and flushes. Messages, rectangles and GPU swap chains on a window of
 * another process are not.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define _GNU_SOURCE
#include "win_private.h"
#include "server.h"

#include <signal.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

uint32_t win_slot;
static int notify_fd = -1;

static void *notifier(void *arg)
{
    (void)arg;
    sigset_t all;
    sigfillset(&all);
    pthread_sigmask(SIG_BLOCK, &all, NULL);
    for (;;) {
        uint64_t v;
        if (read(notify_fd, &v, sizeof v) != sizeof v) {
            if (errno == EINTR || errno == EAGAIN) continue;
            return NULL;
        }
        share_present_pending();
    }
}

static void share_init(void)
{
    if (getenv("WB_NO_DISPLAY") || getenv("WB_NO_WIN_SHARE")) return;   /* tests: HWNDs stay stable */
    wbs_req rq;
    wbs_rsp rs;
    memset(&rq, 0, sizeof rq);
    rq.op = WBS_WIN_SLOT;
    if (!NT_SUCCESS(wbs_call(&rq, -1, &rs, NULL)) || rs.value <= 0) return;
    uint32_t slot = (uint32_t)rs.value;
    int efd = eventfd(0, EFD_CLOEXEC);
    if (efd < 0) return;
    memset(&rq, 0, sizeof rq);
    rq.op = WBS_WIN_NOTIFY;
    if (!NT_SUCCESS(wbs_call(&rq, efd, &rs, NULL))) { close(efd); return; }
    notify_fd = efd;
    pthread_t t;
    if (pthread_create(&t, NULL, notifier, NULL)) { close(efd); notify_fd = -1; return; }
    pthread_detach(t);
    win_slot = slot;
}

void win_share_init(void)
{
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, share_init);
}

void win_publish(wwin *w, int fd)
{
    wbs_req rq;
    wbs_rsp rs;
    memset(&rq, 0, sizeof rq);
    rq.op = WBS_WIN_PUBLISH;
    rq.a = (int64_t)w->hwnd;
    wbs_call(&rq, fd, &rs, NULL);
}

void win_unpublish(wwin *w)
{
    if (!w->shared) return;
    w->shared->stale = 1;
    wbs_req rq;
    wbs_rsp rs;
    memset(&rq, 0, sizeof rq);
    rq.op = WBS_WIN_REMOVE;
    rq.a = (int64_t)w->hwnd;
    wbs_call(&rq, -1, &rs, NULL);
}

void share_sync_style(wwin *w)
{
    if (!w->shared) return;
    w->shared->style = w->style | (w->visible ? WS_VISIBLE : 0);
    w->shared->exstyle = w->exstyle;
}

/* ---------------- windows of other processes ---------------- */

typedef struct {
    uint64_t hwnd;
    struct wb_shared_hdr *hdr;         /* current mapping */
    size_t   size;
    void    *old;                      /* the one before: a DC may still draw there */
    size_t   old_size;
    int      evfd;                     /* the owner's eventfd */
    uint32_t layout;                   /* bumped on every remap: window DCs reload */
    uint32_t used;                     /* LRU stamp */
    wb_surface surf;
} rwin;

#define MAX_REMOTE 8
static rwin rwins[MAX_REMOTE];
static uint32_t rstamp;
static pthread_mutex_t rlock = PTHREAD_MUTEX_INITIALIZER;

static int foreign(uint64_t h)
{
    if (h < WB_HWND_DESKTOP + 4 || (h - WB_HWND_DESKTOP) % 4) return 0;
    uint64_t slot = (h - WB_HWND_DESKTOP) / 4 / MAX_WINDOWS;
    return slot && slot != win_slot && slot < WBS_WIN_SLOTS;
}

static void drop_mapping(rwin *r)
{
    if (r->old) munmap(r->old, r->old_size);
    r->old = r->hdr;
    r->old_size = r->size;
    r->hdr = NULL;
    r->size = 0;
}

/* (re)map the window's pixels; rlock held */
static int remap(rwin *r)
{
    wbs_req rq;
    wbs_rsp rs;
    memset(&rq, 0, sizeof rq);
    rq.op = WBS_WIN_QUERY;
    rq.a = (int64_t)r->hwnd;
    int fd = -1;
    if (!NT_SUCCESS(wbs_call(&rq, -1, &rs, &fd)) || fd < 0) return -1;
    struct stat st;
    void *m = MAP_FAILED;
    if (!fstat(fd, &st) && (size_t)st.st_size > WB_SHARED_HDR)
        m = mmap(NULL, (size_t)st.st_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (m == MAP_FAILED) return -1;
    struct wb_shared_hdr *h = m;
    if (h->magic != WB_SHARED_MAGIC
        || (size_t)h->stride * (size_t)h->height * 4 + WB_SHARED_HDR > (size_t)st.st_size) {
        munmap(m, (size_t)st.st_size);
        return -1;
    }
    if (r->evfd < 0) {
        memset(&rq, 0, sizeof rq);
        rq.op = WBS_WIN_NOTIFY;
        rq.a = (int64_t)r->hwnd;
        int e = -1;
        if (NT_SUCCESS(wbs_call(&rq, -1, &rs, &e))) r->evfd = e;
    }
    drop_mapping(r);
    r->hdr = h;
    r->size = (size_t)st.st_size;
    r->surf.bits = (uint32_t *)((char *)m + WB_SHARED_HDR);
    r->surf.width = h->width;
    r->surf.height = h->height;
    r->surf.stride = h->stride;
    r->surf.dirty = (wb_rect){ 0, 0, 0, 0 };
    r->surf.generation++;
    r->surf.layout = &r->layout;
    r->layout++;
    return 0;
}

/* the cached window, mapped and current; rlock held */
static rwin *lookup(uint64_t h)
{
    if (!foreign(h)) return NULL;
    rwin *r = NULL, *lru = &rwins[0];
    for (int i = 0; i < MAX_REMOTE; i++) {
        if (rwins[i].hwnd == h) { r = &rwins[i]; break; }
        if (rwins[i].used < lru->used) lru = &rwins[i];
    }
    if (!r) {
        r = lru;
        if (r->hwnd) {
            drop_mapping(r);
            drop_mapping(r);
            if (r->evfd >= 0) close(r->evfd);
        }
        memset(r, 0, sizeof *r);
        r->hwnd = h;
        r->evfd = -1;
    }
    if ((!r->hdr || r->hdr->stale) && remap(r) < 0) {
        drop_mapping(r);
        return NULL;
    }
    r->used = ++rstamp;
    return r;
}

NTSTATUS remote_get_surface(uint64_t hwnd, wb_surface_info *si)
{
    pthread_mutex_lock(&rlock);
    rwin *r = lookup(hwnd);
    if (!r) { pthread_mutex_unlock(&rlock); return STATUS_INVALID_HANDLE; }
    memset(si, 0, sizeof *si);
    si->surface = &r->surf;
    si->clips[0] = (wb_rect){ 0, 0, r->surf.width, r->surf.height };
    si->nclip = 1;
    si->clip = si->clips[0];
    pthread_mutex_unlock(&rlock);
    return STATUS_SUCCESS;
}

NTSTATUS remote_flush(uint64_t hwnd)
{
    pthread_mutex_lock(&rlock);
    rwin *r = NULL;
    for (int i = 0; i < MAX_REMOTE && foreign(hwnd); i++) if (rwins[i].hwnd == hwnd) r = &rwins[i];
    if (!r || !r->hdr) { pthread_mutex_unlock(&rlock); return foreign(hwnd) ? STATUS_SUCCESS : STATUS_INVALID_HANDLE; }
    wb_rect d = r->surf.dirty;
    r->surf.dirty = (wb_rect){ 0, 0, 0, 0 };
    int ev = -1;
    if (!rect_empty(&d) && !r->hdr->stale) {
        struct wb_shared_hdr *h = r->hdr;
        while (__atomic_exchange_n(&h->lock, 1, __ATOMIC_ACQUIRE)) {}
        rect_union(&h->dirty, &d);
        h->pending = 1;
        __atomic_store_n(&h->lock, 0, __ATOMIC_RELEASE);
        ev = r->evfd;
    }
    if (ev >= 0) {
        uint64_t one = 1;
        if (write(ev, &one, sizeof one) < 0) {}
    }
    pthread_mutex_unlock(&rlock);
    return STATUS_SUCCESS;
}

NTSTATUS remote_window_long(uint64_t hwnd, LONG index, uint64_t *v)
{
    pthread_mutex_lock(&rlock);
    rwin *r = lookup(hwnd);
    NTSTATUS st = STATUS_SUCCESS;
    if (!r) st = STATUS_INVALID_HANDLE;
    else if (index == GWL_STYLE) *v = r->hdr->style;
    else if (index == GWL_EXSTYLE) *v = r->hdr->exstyle;
    else *v = 0;                       /* the rest stays with the owner */
    pthread_mutex_unlock(&rlock);
    return st;
}
