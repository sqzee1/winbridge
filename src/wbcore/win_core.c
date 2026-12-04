/* win_core.c - window manager state, the GUI driver, geometry and queue helpers
 *
 * The z-order, visible regions and hit-testing of child windows live here;
 * see window.c for the overview.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define _GNU_SOURCE
#include <stdarg.h>
#include "win_private.h"

pthread_mutex_t win_lock = PTHREAD_MUTEX_INITIALIZER;
wclass classes[MAX_CLASSES];
wwin  *windows[MAX_WINDOWS];
queue *queues[MAX_QUEUES];
uint32_t focus_hwnd, active_hwnd, capture_hwnd, hover_hwnd;
wb_point cursor_pos;
wb_point cursor_seen;
int cursor_trace;
void cursor_trace_line(const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    fprintf(stderr, "[cur] %llu t%u %s\n", (unsigned long long)(fps_now_us() % 100000000), cur_tid(), buf);
}     /* the cursor position the program last saw (GetCursorPos, WM_MOUSEMOVE) */
uint8_t keystate[256];     /* bit 7 down, bit 0 toggled */
uint32_t last_click_time, last_click_hwnd, last_click_msg;
wb_point last_click_pt;
int next_x = 100, next_y = 100;
uint32_t win_layout = 1;          /* see wb_surface.layout */
int win_hi = 1;            /* windows[] slots in use are below this */
int64_t z_top, z_bottom;   /* z counters: new top-levels above, new children below */

/* TrackMouseEvent (one pointer, one tracked window) */
uint32_t track_hwnd, track_flags, track_hover_ms;
struct timespec hover_since;
wb_point hover_pt;

/* the window under the pointer (hit-test result, not the capture) */
uint32_t ptr_hwnd;
cb_store cb;

/* last cursor sent to the driver */
uint64_t cursor_id = ~(uint64_t)0;
int cursor_hidden;         /* the last cursor set was "none" */
int ptr_locked;            /* we asked the driver for a pointer lock (SetCursorPos while hidden) */
int clip_on;               /* ClipCursor confines the cursor */
uint32_t move_hwnd;        /* popup in user32's move/size loop */
uint64_t raw_mouse;        /* RegisterRawInputDevices for the mouse: target HWND (1 = focus) | flags << 32; 0 = none */

wb_screen_info screen_default = { 1920, 1080, 60000, 1, 0, 0, "", 120 };


const wb_gui_driver *drv;
int drv_loaded;            /* 0 untried, 1 ok, -1 failed */
int display_state;         /* 0 untried, 1 ok, -1 none */

const wb_gui_driver *gui_driver(void)
{
    if (drv_loaded) return drv_loaded > 0 ? drv : NULL;
    char path[PATH_MAX];
    const char *env = getenv("WB_GUI_DRIVER");
    if (env) snprintf(path, sizeof path, "%s", env);
    else snprintf(path, sizeof path, "%s/../winbridge-gui.so", wb_builtin_dir());
    void *h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    wb_gui_entry_fn entry = h ? (wb_gui_entry_fn)dlsym(h, WB_GUI_ENTRY) : NULL;
    drv = entry ? entry() : NULL;
    if (!drv || drv->version != WB_GUI_VERSION) {
        if (getenv("WB_DEBUG")) fprintf(stderr, "winbridge: no GUI driver (%s): %s\n", path, h ? "bad version" : dlerror());
        drv = NULL;
        drv_loaded = -1;
        return NULL;
    }
    drv_loaded = 1;
    return drv;
}

/* display connection; call without win_lock */
const wb_gui_driver *display(void)
{
    static pthread_mutex_t once = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&once);
    cursor_trace = getenv("WB_CURSOR_TRACE") != NULL;
    if (!display_state && getenv("WB_NO_DISPLAY")) display_state = -1;    /* tests: windows stay off screen */
    if (!display_state) {
        const wb_gui_driver *d = gui_driver();
        display_state = d && d->init(&host_callbacks) == 0 ? 1 : -1;
        if (display_state < 0 && getenv("WB_DEBUG")) fprintf(stderr, "winbridge: no Wayland display\n");
    }
    pthread_mutex_unlock(&once);
    return display_state > 0 ? drv : NULL;
}

/* the screen; without a display (yet), a plain 1080p one */
void get_screen(wb_screen_info *si)
{
    if (display_state > 0) drv->screen_info(si);
    else *si = screen_default;
    if (si->width <= 0 || si->height <= 0) *si = screen_default;
}


uint32_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

wwin *get_win(uint64_t h)
{
    if (h < WB_HWND_DESKTOP + 4 || (h - WB_HWND_DESKTOP) % 4) return NULL;
    uint64_t i = ((h - WB_HWND_DESKTOP) / 4) % MAX_WINDOWS;     /* the slot bits name the owning process */
    return windows[i] && windows[i]->used && windows[i]->hwnd == h ? windows[i] : NULL;
}

wwin *top_of(wwin *w)
{
    while (w && (w->style & WS_CHILD)) w = get_win(w->parent);
    return w;
}

/* client origin of w in its top-level surface */
void origin_in_top(wwin *w, int *x, int *y)
{
    *x = 0; *y = 0;
    while (w && (w->style & WS_CHILD)) {
        *x += w->wr.left;
        *y += w->wr.top;
        w = get_win(w->parent);
    }
}

/* client origin of w in screen coordinates */
void screen_origin(wwin *w, int *x, int *y)
{
    wwin *t = top_of(w);
    origin_in_top(w, x, y);
    if (t) { *x += t->wr.left; *y += t->wr.top; }
}

/* visible within its top-level: the window and its child ancestors (the
 * top-level's own visibility does not matter: hidden ones still draw) */
int really_visible(wwin *w)
{
    for (; w && is_child(w); w = get_win(w->parent)) if (!w->visible) return 0;
    return 1;
}

/* the visible region of w in its top-level surface's coordinates (y-x
 * banded rect list); returns the count, -1 when it does not fit in cap */
int vis_region(wwin *w, wb_rect *out, int cap)
{
    enum { CAP = 512 };
    wb_rect *a = malloc(CAP * sizeof *a), *b = malloc(CAP * sizeof *b), *sub = malloc(CAP * sizeof *sub);
    int32_t *scratch = malloc(WBR_SCRATCH(CAP, CAP) * sizeof *scratch);
    int n = 0, ox, oy;
    if (!a || !b || !sub || !scratch) { n = -1; goto out; }
    origin_in_top(w, &ox, &oy);
    a[0] = (wb_rect){ ox, oy, ox + client_w(w), oy + client_h(w) };
    n = rect_empty(&a[0]) ? 0 : 1;
    /* up the chain: clip to each parent's client area, cut siblings above */
    for (wwin *cur = w; n > 0 && is_child(cur); cur = get_win(cur->parent)) {
        wwin *p = get_win(cur->parent);
        if (!p) break;
        int px, py;
        origin_in_top(p, &px, &py);
        wb_rect pr = { px, py, px + client_w(p), py + client_h(p) };
        int k = 0;
        for (int i = 0; i < n; i++) if (rect_intersect(&b[k], &a[i], &pr)) k++;
        memcpy(a, b, (size_t)k * sizeof *a);
        n = k;
        if (!(cur->style & WS_CLIPSIBLINGS) || !n) continue;
        int ns = 0;
        for (int i = 1; i < win_hi && ns < CAP; i++) {
            wwin *s = windows[i];
            if (!s || !s->used || s == cur || !is_child(s) || s->parent != cur->parent || !s->visible || s->z <= cur->z) continue;
            sub[ns++] = (wb_rect){ px + s->wr.left, py + s->wr.top, px + s->wr.right, py + s->wr.bottom };
        }
        if (!ns) continue;
        int r = wbr_op(a, n, sub, ns, WBR_DIFF, b, CAP, scratch);
        if (r < 0) { n = -1; goto out; }
        memcpy(a, b, (size_t)r * sizeof *a);
        n = r;
    }
    if (n > 0 && (w->style & WS_CLIPCHILDREN)) {
        int ns = 0;
        for (int i = 1; i < win_hi && ns < CAP; i++) {
            wwin *c = windows[i];
            if (!c || !c->used || !is_child(c) || c->parent != w->hwnd || !c->visible) continue;
            sub[ns++] = (wb_rect){ ox + c->wr.left, oy + c->wr.top, ox + c->wr.right, oy + c->wr.bottom };
        }
        if (ns) {
            int r = wbr_op(a, n, sub, ns, WBR_DIFF, b, CAP, scratch);
            if (r < 0) { n = -1; goto out; }
            memcpy(a, b, (size_t)r * sizeof *a);
            n = r;
        }
    }
    if (n > cap) n = -1;
    else if (n > 0) memcpy(out, a, (size_t)n * sizeof *a);
out:
    free(a); free(b); free(sub); free(scratch);
    return n;
}

/* topmost visible child of p at (x, y) in p's client coordinates */
wwin *child_at(wwin *p, int x, int y, int flags, uint32_t skip)
{
    wwin *best = NULL;
    for (int i = 1; i < win_hi; i++) {
        wwin *c = windows[i];
        if (!c || !c->used || !is_child(c) || c->parent != p->hwnd || c->hwnd == skip) continue;
        if (!c->visible && (flags & WB_WFP_SKIPINVISIBLE)) continue;
        if ((c->style & WS_DISABLED) && (flags & WB_WFP_SKIPDISABLED)) continue;
        if (x < c->wr.left || x >= c->wr.right || y < c->wr.top || y >= c->wr.bottom) continue;
        if (!best || c->z > best->z) best = c;
    }
    return best;
}

/* the deepest window at (x, y) of top-level t's client coordinates: what
 * gets mouse input (disabled children pass it to their parent) */
wwin *hit_window(wwin *t, int x, int y, uint32_t skip)
{
    wwin *w = t;
    for (;;) {
        wwin *c = child_at(w, x, y, WB_WFP_SKIPINVISIBLE | WB_WFP_SKIPDISABLED, skip);
        if (!c) return w;
        x -= c->wr.left;
        y -= c->wr.top;
        w = c;
    }
}

/* siblings of w (same parent, or all top-levels), excluding w */
int same_level(const wwin *a, const wwin *b)
{
    return a != b && is_child(a) == is_child(b) && parent_of(a) == parent_of(b);
}

/* z-order: put w just below `below` (NULL: at the top; (wwin*)1: at the bottom) */
void z_place(wwin *w, wwin *below)
{
    if (!below) { w->z = ++z_top; return; }
    if (below == (wwin *)1) { w->z = --z_bottom; return; }
    int64_t z = below->z - 1;
    for (int i = 1; i < win_hi; i++) {
        wwin *s = windows[i];
        if (s && s->used && same_level(s, w) && s != below && s->z <= z) s->z--;
    }
    w->z = z;
    if (z <= z_bottom) z_bottom = z - 1;
}

/* invalidate r (client coordinates of w; NULL = all) on w, and on its
 * children when w does not clip them (they paint over what w repaints) */
void invalidate(wwin *w, const wb_rect *r, int erase)
{
    if (!w->visible) return;
    wb_rect full = { 0, 0, client_w(w), client_h(w) }, x = full;
    if (r && !rect_intersect(&x, r, &full)) return;
    rect_union(&w->update, &x);
    if (!rect_empty(&w->update)) mark_update(w);
    if (erase) w->erase = 1;
    queue *q = get_queue(w->tid, 0);
    if (q) wake(q);
    if (w->style & WS_CLIPCHILDREN) return;
    for (int i = 1; i < win_hi; i++) {
        wwin *c = windows[i];
        if (!c || !c->used || !is_child(c) || c->parent != w->hwnd || !c->visible) continue;
        wb_rect cr = { x.left - c->wr.left, x.top - c->wr.top, x.right - c->wr.left, x.bottom - c->wr.top };
        invalidate(c, &cr, erase);
    }
}

WCHAR *wdup(const WCHAR *s)
{
    int n = wlen(s);
    WCHAR *d = malloc((size_t)(n + 1) * sizeof(WCHAR));
    if (d) { if (n) memcpy(d, s, (size_t)n * sizeof(WCHAR)); d[n] = 0; }
    return d;
}

void to_utf8(const WCHAR *s, char *out, size_t cap)
{
    if (!s) { out[0] = 0; return; }
    wb_utf16_to_utf8(s, (size_t)wlen(s), out, cap);
}

int wcsicmp_(const WCHAR *a, const WCHAR *b)
{
    for (;; a++, b++) {
        WCHAR x = *a >= 'a' && *a <= 'z' ? *a - 32 : *a, y = *b >= 'a' && *b <= 'z' ? *b - 32 : *b;
        if (x != y || !x) return x - y;
    }
}


/* w waits for WM_PAINT: its thread's queue lists it, so GetMessage and
 * GetQueueStatus need not walk every window (Qt asks thousands of times a frame) */
void mark_update(wwin *w)
{
    w->has_update = 1;
    queue *q = get_queue(w->tid, 1);
    if (!q) return;
    for (int i = 0; i < q->npaint; i++) if (q->paint[i] == w->hwnd) return;
    if (q->npaint == q->paint_cap) {
        int cap = q->paint_cap ? q->paint_cap * 2 : 32;
        uint32_t *n = realloc(q->paint, (size_t)cap * sizeof *n);
        if (!n) return;
        q->paint = n;
        q->paint_cap = cap;
    }
    q->paint[q->npaint++] = w->hwnd;
}

/* the first visible window of q waiting for WM_PAINT (hfilter: 0 any, else that HWND);
 * entries that no longer wait leave the list; lock held */
wwin *next_paint(queue *q, uint64_t hfilter)
{
    for (int i = 0; i < q->npaint; ) {
        wwin *w = get_win(q->paint[i]);
        if (!w || !w->used || w->tid != q->tid || !w->has_update) {
            q->paint[i] = q->paint[--q->npaint];
            continue;
        }
        if (w->visible && (!hfilter || w->hwnd == hfilter)) return w;
        i++;
    }
    return NULL;
}

queue *get_queue(uint32_t tid, int create)
{
    for (int i = 0; i < MAX_QUEUES; i++) if (queues[i] && queues[i]->tid == tid) return queues[i];
    if (!create) return NULL;
    for (int i = 0; i < MAX_QUEUES; i++) {
        if (queues[i]) continue;
        queue *q = calloc(1, sizeof *q);
        if (!q) return NULL;
        q->tid = tid;
        q->event = wb_obj_new(WB_OBJ_EVENT);
        if (!q->event) { free(q); return NULL; }
        q->event->u.event.manual = 1;
        queues[i] = q;
        return q;
    }
    return NULL;
}

int push_entry(queue *q, const entry *e)
{
    if (q->n == q->cap) {
        size_t ncap = q->cap ? q->cap * 2 : 64;
        entry *n = realloc(q->posted, ncap * sizeof *n);
        if (!n) return -1;
        q->posted = n;
        q->cap = ncap;
    }
    q->posted[q->n++] = *e;
    wake(q);
    return 0;
}

int post_to(queue *q, uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp)
{
    entry e;
    memset(&e, 0, sizeof e);
    fill_msg(&e.m, hwnd, msg, wp, lp);
    return push_entry(q, &e);
}

int post_win(wwin *w, uint32_t msg, uint64_t wp, uint64_t lp)
{
    queue *q = get_queue(w->tid, 1);
    return q ? post_to(q, w->hwnd, msg, wp, lp) : -1;
}

void send_notify(wwin *w, uint32_t msg, uint64_t wp, uint64_t lp)
{
    queue *q = get_queue(w->tid, 1);
    sent *s = q ? calloc(1, sizeof *s) : NULL;
    if (!s) return;
    fill_msg(&s->m, w->hwnd, msg, wp, lp);
    s->notify = 1;
    if (q->sent_tail) q->sent_tail->next = s; else q->sent_head = s;
    q->sent_tail = s;
    wake(q);
}
