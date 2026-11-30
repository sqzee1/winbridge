/* window.c - the window manager: what win32k.sys does on Windows.
 *
 * Window classes, windows, per-thread message queues, timers, paint
 * bookkeeping and the pixels of top-level windows live here; user32 (PE)
 * calls in through the NtUser* services and runs window procedures itself.
 * The display is winbridge-gui.so (src/gui), loaded on the first window
 * shown or the first text request: its event thread reports input and
 * window events through the wb_gui_host callbacks below.
 *
 * Message retrieval order, as on Windows: sent messages, posted and input
 * messages (in arrival order), WM_QUIT, WM_PAINT, WM_TIMER.
 *
 * Child windows draw into their top-level's surface through a visible
 * region computed here (parent clipping, WS_CLIPSIBLINGS against siblings
 * above, WS_CLIPCHILDREN), and get mouse input from a hit-test over the
 * z-order. Owned popups become xdg_popups placed relative to their owner:
 * screen coordinates are a consistent fiction (Wayland gives none).
 *
 * Limits: top-level windows have no non-client area of their own (the
 * compositor draws the frame, or the app draws a custom one in its client
 * area); update regions are bounding rectangles.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define _GNU_SOURCE
#include "wbcore.h"
#include "gui/gui.h"
#include "wb/guiinfo.h"
#include "wb/rgnops.h"
#include "wb/fileinfo.h"

#include <dlfcn.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

/* ---- Win32 constants used here ---- */
#define WM_NULL         0x0000
#define WM_SIZE         0x0005
#define WM_ACTIVATE     0x0006
#define WM_SETFOCUS     0x0007
#define WM_KILLFOCUS    0x0008
#define WM_PAINT        0x000F
#define WM_CLOSE        0x0010
#define WM_QUIT         0x0012
#define WM_KEYDOWN      0x0100
#define WM_KEYUP        0x0101
#define WM_CHAR         0x0102
#define WM_SYSKEYDOWN   0x0104
#define WM_SYSKEYUP     0x0105
#define WM_SYSCHAR      0x0106
#define WM_TIMER        0x0113
#define WM_MOUSEMOVE    0x0200
#define WM_LBUTTONDOWN  0x0201
#define WM_LBUTTONUP    0x0202
#define WM_LBUTTONDBLCLK 0x0203
#define WM_RBUTTONDOWN  0x0204
#define WM_RBUTTONUP    0x0205
#define WM_RBUTTONDBLCLK 0x0206
#define WM_MBUTTONDOWN  0x0207
#define WM_MBUTTONUP    0x0208
#define WM_MBUTTONDBLCLK 0x0209
#define WM_MOUSEWHEEL   0x020A
#define WM_XBUTTONDOWN  0x020B
#define WM_MOUSEHWHEEL  0x020E
#define WM_MOUSEHOVER   0x02A1
#define WM_NCMOUSELEAVE 0x02A2
#define WM_MOUSELEAVE   0x02A3
#define WM_CANCELMODE   0x001F
#define WM_DESTROYCLIPBOARD 0x0307
#define WM_USER         0x0400

#define WS_POPUP        0x80000000u
#define WS_CHILD        0x40000000u
#define WS_MINIMIZE     0x20000000u
#define WS_VISIBLE      0x10000000u
#define WS_DISABLED     0x08000000u
#define WS_CLIPSIBLINGS 0x04000000u
#define WS_CLIPCHILDREN 0x02000000u
#define WS_MAXIMIZE     0x01000000u
#define WS_CAPTION      0x00C00000u
#define WS_EX_TOPMOST   0x00000008u
#define WS_EX_TOOLWINDOW 0x00000080u
#define CS_DBLCLKS      0x0008u

#define SWP_NOZORDER    0x0004
#define HWND_TOP        0
#define HWND_BOTTOM     1
#define HWND_TOPMOST    ((uint64_t)-1)
#define HWND_NOTOPMOST  ((uint64_t)-2)

#define TME_HOVER     0x00000001u
#define TME_LEAVE     0x00000002u
#define TME_NONCLIENT 0x00000010u
#define TME_QUERY     0x40000000u
#define TME_CANCEL    0x80000000u

#define MK_XBUTTON1 0x20
#define MK_XBUTTON2 0x40
#define VK_XBUTTON1 0x05
#define VK_XBUTTON2 0x06
#define CW_USEDEFAULT   ((int32_t)0x80000000)

#define GWLP_WNDPROC    (-4)
#define GWLP_HINSTANCE  (-6)
#define GWLP_HWNDPARENT (-8)
#define GWLP_ID         (-12)
#define GWL_STYLE       (-16)
#define GWL_EXSTYLE     (-20)
#define GWLP_USERDATA   (-21)
#define GCLP_WNDPROC_   (-24)    /* class fields, via NtUserGetWindowLong(-1000 + index) */

#define SWP_NOSIZE      0x0001
#define SWP_NOMOVE      0x0002
#define SWP_SHOWWINDOW  0x0040
#define SWP_HIDEWINDOW  0x0080

#define SW_HIDE         0

#define MK_LBUTTON 0x01
#define MK_RBUTTON 0x02
#define MK_SHIFT   0x04
#define MK_CONTROL 0x08
#define MK_MBUTTON 0x10

#define VK_LBUTTON 0x01
#define VK_RBUTTON 0x02
#define VK_MBUTTON 0x04
#define VK_SHIFT   0x10
#define VK_CONTROL 0x11
#define VK_MENU    0x12
#define VK_F10     0x79

#define STATUS_CANNOT_FIND_CLASS ((NTSTATUS)0xC0000034)

/* ---- host-side views of Win32 structures (x64 layouts) ---- */
typedef struct {
    uint32_t cbSize, style;
    void    *lpfnWndProc;
    int32_t  cbClsExtra, cbWndExtra;
    void    *hInstance, *hIcon, *hCursor, *hbrBackground;
    const WCHAR *lpszMenuName, *lpszClassName;
    void    *hIconSm;
} w_wndclassex;
_Static_assert(sizeof(w_wndclassex) == 80, "WNDCLASSEXW");

typedef struct {
    void    *lpCreateParams, *hInstance, *hMenu, *hwndParent;
    int32_t  cy, cx, y, x;
    int32_t  style;
    const WCHAR *lpszName, *lpszClass;
    uint32_t dwExStyle;
} w_createstruct;
_Static_assert(sizeof(w_createstruct) == 80, "CREATESTRUCTW");

typedef struct {
    void    *hdc;
    int32_t  fErase;
    wb_rect  rcPaint;
    int32_t  fRestore, fIncUpdate;
    uint8_t  rgbReserved[32];
} w_paintstruct;
_Static_assert(sizeof(w_paintstruct) == 72, "PAINTSTRUCT");

/* ---- objects ---- */

#define MAX_CLASSES 256
#define MAX_WINDOWS 4096
#define MAX_QUEUES  256
#define CLASS_ATOM_BASE 0xC000

typedef struct {
    int      used;
    WCHAR    name[256];
    uint32_t style;
    void    *wndproc;
    int32_t  cls_extra, wnd_extra;
    void    *inst, *icon, *cursor, *brush, *icon_sm;
    void    *menu_name;
    uint8_t *extra;
} wclass;

typedef struct {
    int       used;
    uint32_t  hwnd;
    wclass   *cls;
    void     *wndproc;
    uint32_t  style, exstyle;
    uint32_t  parent, owner;       /* HWNDs */
    wb_rect   wr;                  /* window rect: screen coords (top-level) / parent client coords (child) */
    WCHAR    *text;
    uint32_t  tid;
    void     *inst;
    uint64_t  id;
    uint64_t  userdata;
    uint8_t  *extra;
    int       visible;
    int       has_update, erase;
    wb_rect   update;              /* client coords */
    /* top-level pixels */
    wb_surface *surf;
    uint32_t  *old_bits;
    size_t     old_size, bits_size;
    void      *drv;                /* driver surface */
    int        drv_shown;
    int        drv_kind;           /* WB_SURF_* it was created as */
    uint32_t   pop_parent;         /* popup / transient: the top-level it hangs from */
    int64_t    z;                  /* among siblings: higher = above */
    int        custom_frame;       /* the app draws its own frame: no server decorations */
    uint32_t   lflags, lkey, lalpha;   /* layered: WB_LAYERED_*, color key (pixel), constant alpha */
    int64_t    defer_ms;           /* present held back since (CLOCK_MONOTONIC ms) while the tree paints */
} wwin;

typedef struct entry {
    wb_msg m;
    int    internal;               /* INT_* */
    int    a, b, c;
} entry;

enum { INT_NONE = 0, INT_CONFIGURE, INT_FOCUS };

typedef struct sent {
    wb_msg m;
    struct sent *next;
    int    notify;
    int    done;
    uint64_t result;
    struct queue *from;
} sent;

typedef struct timer {
    uint32_t hwnd;
    uint64_t id;
    uint32_t elapse;
    void    *proc;
    struct timespec due;
    struct timer *next;
} timer;

typedef struct { uint32_t time, lparam, vk; uint32_t ch; } keychar;

typedef struct queue {
    uint32_t  tid;
    entry    *posted;
    size_t    n, cap;
    sent     *sent_head, *sent_tail;
    sent     *processing[32];
    int       nproc;
    sent     *waiting[32];
    int       nwait;
    timer    *timers;
    wb_object *event;              /* manual reset: set when something arrives */
    HANDLE    event_handle;
    int       quit;
    uint64_t  quit_code;
    keychar   chars[16];
    int       nchar;
} queue;

static pthread_mutex_t win_lock = PTHREAD_MUTEX_INITIALIZER;
static wclass classes[MAX_CLASSES];
static wwin  *windows[MAX_WINDOWS];
static queue *queues[MAX_QUEUES];
static uint32_t focus_hwnd, active_hwnd, capture_hwnd, hover_hwnd;
static wb_point cursor_pos;
static uint8_t keystate[256];     /* bit 7 down, bit 0 toggled */
static uint32_t last_click_time, last_click_hwnd, last_click_msg;
static wb_point last_click_pt;
static int next_x = 100, next_y = 100;
static int win_hi = 1;            /* windows[] slots in use are below this */
static int64_t z_top, z_bottom;   /* z counters: new top-levels above, new children below */

/* TrackMouseEvent (one pointer, one tracked window) */
static uint32_t track_hwnd, track_flags, track_hover_ms;
static struct timespec hover_since;
static wb_point hover_pt;

/* the window under the pointer (hit-test result, not the capture) */
static uint32_t ptr_hwnd;

/* clipboard: one store per process */
typedef struct { uint32_t format; uint32_t size; uint8_t *data; } cb_item;
static struct {
    cb_item  items[32];
    int      n;
    uint32_t seq, owner, opener, opener_tid;
    int      open, dirty;
    int      foreign;              /* another client holds the selection; not fetched yet */
} cb;

/* last cursor sent to the driver */
static uint64_t cursor_id = ~(uint64_t)0;

static wb_screen_info screen_default = { 1920, 1080, 60000, 1, 0, 0, "" };

/* ---------------- GUI driver ---------------- */

static const wb_gui_driver *drv;
static int drv_loaded;            /* 0 untried, 1 ok, -1 failed */
static int display_state;         /* 0 untried, 1 ok, -1 none */
static const wb_gui_host host_callbacks;

static const wb_gui_driver *gui_driver(void)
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
static const wb_gui_driver *display(void)
{
    static pthread_mutex_t once = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&once);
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
static void get_screen(wb_screen_info *si)
{
    if (display_state > 0) drv->screen_info(si);
    else *si = screen_default;
    if (si->width <= 0 || si->height <= 0) *si = screen_default;
}

/* ---------------- helpers ---------------- */

static uint32_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

static uint32_t cur_tid(void) { return wb_cur_thread ? wb_cur_thread->u.thread.tid : 0; }

static queue *get_queue(uint32_t tid, int create);
static void wake(queue *q);

static wwin *get_win(uint64_t h)
{
    if (h < WB_HWND_DESKTOP + 4 || (h - WB_HWND_DESKTOP) % 4) return NULL;
    uint64_t i = (h - WB_HWND_DESKTOP) / 4;
    return i < MAX_WINDOWS && windows[i] && windows[i]->used ? windows[i] : NULL;
}

static int rect_empty(const wb_rect *r) { return r->left >= r->right || r->top >= r->bottom; }

static void rect_union(wb_rect *d, const wb_rect *s)
{
    if (rect_empty(s)) return;
    if (rect_empty(d)) { *d = *s; return; }
    if (s->left < d->left) d->left = s->left;
    if (s->top < d->top) d->top = s->top;
    if (s->right > d->right) d->right = s->right;
    if (s->bottom > d->bottom) d->bottom = s->bottom;
}

static int rect_intersect(wb_rect *d, const wb_rect *a, const wb_rect *b)
{
    d->left = a->left > b->left ? a->left : b->left;
    d->top = a->top > b->top ? a->top : b->top;
    d->right = a->right < b->right ? a->right : b->right;
    d->bottom = a->bottom < b->bottom ? a->bottom : b->bottom;
    if (rect_empty(d)) { memset(d, 0, sizeof *d); return 0; }
    return 1;
}

static int client_w(const wwin *w) { return w->wr.right - w->wr.left; }
static int client_h(const wwin *w) { return w->wr.bottom - w->wr.top; }

static wwin *top_of(wwin *w)
{
    while (w && (w->style & WS_CHILD)) w = get_win(w->parent);
    return w;
}

/* client origin of w in its top-level surface */
static void origin_in_top(wwin *w, int *x, int *y)
{
    *x = 0; *y = 0;
    while (w && (w->style & WS_CHILD)) {
        *x += w->wr.left;
        *y += w->wr.top;
        w = get_win(w->parent);
    }
}

/* client origin of w in screen coordinates */
static void screen_origin(wwin *w, int *x, int *y)
{
    wwin *t = top_of(w);
    origin_in_top(w, x, y);
    if (t) { *x += t->wr.left; *y += t->wr.top; }
}

static int is_child(const wwin *w) { return (w->style & WS_CHILD) != 0; }

static uint32_t parent_of(const wwin *w) { return is_child(w) ? w->parent : 0; }

/* visible within its top-level: the window and its child ancestors (the
 * top-level's own visibility does not matter: hidden ones still draw) */
static int really_visible(wwin *w)
{
    for (; w && is_child(w); w = get_win(w->parent)) if (!w->visible) return 0;
    return 1;
}

/* the visible region of w in its top-level surface's coordinates (y-x
 * banded rect list); returns the count, -1 when it does not fit in cap */
static int vis_region(wwin *w, wb_rect *out, int cap)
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
static wwin *child_at(wwin *p, int x, int y, int flags, uint32_t skip)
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
static wwin *hit_window(wwin *t, int x, int y, uint32_t skip)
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
static int same_level(const wwin *a, const wwin *b)
{
    return a != b && is_child(a) == is_child(b) && parent_of(a) == parent_of(b);
}

/* z-order: put w just below `below` (NULL: at the top; (wwin*)1: at the bottom) */
static void z_place(wwin *w, wwin *below)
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
static void invalidate(wwin *w, const wb_rect *r, int erase)
{
    if (!w->visible) return;
    wb_rect full = { 0, 0, client_w(w), client_h(w) }, x = full;
    if (r && !rect_intersect(&x, r, &full)) return;
    rect_union(&w->update, &x);
    w->has_update = !rect_empty(&w->update);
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

static int wlen(const WCHAR *s) { int n = 0; if (s) while (s[n]) n++; return n; }

static WCHAR *wdup(const WCHAR *s)
{
    int n = wlen(s);
    WCHAR *d = malloc((size_t)(n + 1) * sizeof(WCHAR));
    if (d) { if (n) memcpy(d, s, (size_t)n * sizeof(WCHAR)); d[n] = 0; }
    return d;
}

static void to_utf8(const WCHAR *s, char *out, size_t cap)
{
    if (!s) { out[0] = 0; return; }
    wb_utf16_to_utf8(s, (size_t)wlen(s), out, cap);
}

static int wcsicmp_(const WCHAR *a, const WCHAR *b)
{
    for (;; a++, b++) {
        WCHAR x = *a >= 'a' && *a <= 'z' ? *a - 32 : *a, y = *b >= 'a' && *b <= 'z' ? *b - 32 : *b;
        if (x != y || !x) return x - y;
    }
}

/* ---------------- queues ---------------- */

static queue *get_queue(uint32_t tid, int create)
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

static void wake(queue *q) { wb_event_signal(q->event, 1); }

static int push_entry(queue *q, const entry *e)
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

static void fill_msg(wb_msg *m, uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp)
{
    memset(m, 0, sizeof *m);
    m->hwnd = hwnd;
    m->message = msg;
    m->wparam = wp;
    m->lparam = lp;
    m->time = now_ms();
    m->pt = cursor_pos;
}

static int post_to(queue *q, uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp)
{
    entry e;
    memset(&e, 0, sizeof e);
    fill_msg(&e.m, hwnd, msg, wp, lp);
    return push_entry(q, &e);
}

static int post_win(wwin *w, uint32_t msg, uint64_t wp, uint64_t lp)
{
    queue *q = get_queue(w->tid, 1);
    return q ? post_to(q, w->hwnd, msg, wp, lp) : -1;
}

static void send_notify(wwin *w, uint32_t msg, uint64_t wp, uint64_t lp)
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

/* ---------------- surfaces ---------------- */

static int surface_resize(wwin *w, int cw, int ch)
{
    if (cw < 1) cw = 1;
    if (ch < 1) ch = 1;
    wb_surface *s = w->surf;
    if (!s) {
        s = calloc(1, sizeof *s);
        if (!s) return -1;
        w->surf = s;
    }
    if (s->bits && s->width == cw && s->height == ch) return 0;
    size_t size = (size_t)cw * ch * 4;
    uint32_t *bits = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (bits == MAP_FAILED) return -1;
    for (size_t i = 0; i < (size_t)cw * ch; i++) bits[i] = 0xFFFFFFFF;
    if (s->bits) {
        int cpw = s->width < cw ? s->width : cw, cph = s->height < ch ? s->height : ch;
        for (int y = 0; y < cph; y++) memcpy(bits + (size_t)y * cw, s->bits + (size_t)y * s->stride, (size_t)cpw * 4);
        if (w->old_bits) munmap(w->old_bits, w->old_size);    /* two resizes ago: nobody draws there now */
        w->old_bits = s->bits;
        w->old_size = w->bits_size;
    }
    s->bits = bits;
    s->width = cw;
    s->height = ch;
    s->stride = cw;
    s->dirty = (wb_rect){ 0, 0, cw, ch };
    s->generation++;
    w->bits_size = size;
    return 0;
}

typedef struct { void *drv; const uint32_t *bits; int stride, w, h; wb_rect r; int use_fx; wb_present_fx fx; } present_job;

/* a visible window of top's tree still waits for WM_PAINT: presenting now would show
 * the parent's background where the children have not drawn yet (flicker on resize) */
static int tree_paint_pending(wwin *top)
{
    if (!top->visible) return 0;
    if (top->has_update) return 1;
    for (int i = 1; i < win_hi; i++) {
        wwin *c = windows[i];
        if (!c || !c->used || !c->has_update || !c->visible || !(c->style & WS_CHILD)) continue;
        wwin *p = c;
        while (p && (p->style & WS_CHILD) && p->visible) p = get_win(p->parent);
        if (p == top) return 1;
    }
    return 0;
}

/* take the dirty rectangle of w for presenting; lock held */
static int take_present(wwin *w, present_job *j)
{
    wb_surface *s = w->surf;
    if (!s || !w->drv || !w->drv_shown || rect_empty(&s->dirty)) return 0;
    if (tree_paint_pending(w)) {                  /* the tree's last EndPaint presents */
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        int64_t ms = (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
        if (!w->defer_ms) w->defer_ms = ms;
        if (ms - w->defer_ms < 100) return 0;     /* an app that never paints still shows up */
    }
    w->defer_ms = 0;
    wb_rect full = { 0, 0, s->width, s->height }, d;
    if (!rect_intersect(&d, &s->dirty, &full)) { s->dirty = (wb_rect){ 0, 0, 0, 0 }; return 0; }
    j->drv = w->drv;
    j->bits = s->bits;
    j->stride = s->stride;
    j->w = s->width;
    j->h = s->height;
    j->r = d;
    j->use_fx = (w->lflags & WB_LAYERED_ON) != 0;
    if (j->use_fx) {
        j->fx.per_pixel = (w->lflags & WB_LAYERED_PIXEL) != 0;
        j->fx.use_key = (w->lflags & WB_LAYERED_KEY) != 0;
        j->fx.key = w->lkey;
        j->fx.const_alpha = (w->lflags & WB_LAYERED_ALPHA) ? (int)w->lalpha : 255;
    }
    s->dirty = (wb_rect){ 0, 0, 0, 0 };
    return 1;
}

static void do_present(const present_job *j)
{
    if (drv) drv->present(j->drv, j->bits, j->stride, j->w, j->h, j->r.left, j->r.top,
                          j->r.right - j->r.left, j->r.bottom - j->r.top, j->use_fx ? &j->fx : NULL);
}

/* present every dirty top-level window of a thread; call without the lock */
static void flush_thread(uint32_t tid)
{
    present_job jobs[16];
    int n = 0;
    pthread_mutex_lock(&win_lock);
    for (int i = 1; i < win_hi && n < 16; i++) {
        wwin *w = windows[i];
        if (w && w->used && w->tid == tid && w->surf && take_present(w, &jobs[n])) n++;
    }
    pthread_mutex_unlock(&win_lock);
    for (int i = 0; i < n; i++) do_present(&jobs[i]);
}

/* ---------------- driver callbacks (event thread) ---------------- */

static void h_configure(uint32_t hwnd, int width, int height, int flags)
{
    pthread_mutex_lock(&win_lock);
    wwin *w = get_win(hwnd);
    queue *q = w ? get_queue(w->tid, 1) : NULL;
    if (q) {
        entry e;
        memset(&e, 0, sizeof e);
        fill_msg(&e.m, hwnd, WM_NULL, 0, 0);
        e.internal = INT_CONFIGURE;
        e.a = width;
        e.b = height;
        e.c = flags;
        push_entry(q, &e);
    }
    pthread_mutex_unlock(&win_lock);
}

/* the compositor placed a popup: x, y relative to its parent surface */
static void h_popup_configure(uint32_t hwnd, int x, int y, int width, int height)
{
    pthread_mutex_lock(&win_lock);
    wwin *w = get_win(hwnd), *p = w ? get_win(w->pop_parent) : NULL;
    if (w && p) {
        int cw = width > 0 ? width : client_w(w), ch = height > 0 ? height : client_h(w);
        w->wr = (wb_rect){ p->wr.left + x, p->wr.top + y, p->wr.left + x + cw, p->wr.top + y + ch };
    }
    pthread_mutex_unlock(&win_lock);
}

/* the compositor dismissed a popup (its parent went away, or it decided so) */
static void h_popup_done(uint32_t hwnd)
{
    pthread_mutex_lock(&win_lock);
    wwin *w = get_win(hwnd);
    if (w) post_win(w, WM_CANCELMODE, 0, 0);
    pthread_mutex_unlock(&win_lock);
}

/* another client took the selection: the local clipboard is stale */
static void h_selection_lost(void)
{
    pthread_mutex_lock(&win_lock);
    for (int i = 0; i < cb.n; i++) free(cb.items[i].data);
    cb.n = 0;
    uint32_t old = cb.owner;
    cb.owner = 0;
    cb.foreign = 1;
    cb.seq++;
    wwin *o = get_win(old);
    if (o) post_win(o, WM_DESTROYCLIPBOARD, 0, 0);
    pthread_mutex_unlock(&win_lock);
}

static void h_close(uint32_t hwnd)
{
    pthread_mutex_lock(&win_lock);
    wwin *w = get_win(hwnd);
    if (w) send_notify(w, WM_CLOSE, 0, 0);
    pthread_mutex_unlock(&win_lock);
}

static uint64_t mk_flags(void)
{
    uint64_t f = 0;
    if (keystate[VK_LBUTTON] & 0x80) f |= MK_LBUTTON;
    if (keystate[VK_RBUTTON] & 0x80) f |= MK_RBUTTON;
    if (keystate[VK_MBUTTON] & 0x80) f |= MK_MBUTTON;
    if (keystate[VK_SHIFT] & 0x80)   f |= MK_SHIFT;
    if (keystate[VK_CONTROL] & 0x80) f |= MK_CONTROL;
    if (keystate[VK_XBUTTON1] & 0x80) f |= MK_XBUTTON1;
    if (keystate[VK_XBUTTON2] & 0x80) f |= MK_XBUTTON2;
    return f;
}

static uint64_t pack_pt(int x, int y) { return ((uint64_t)(uint16_t)(int16_t)y << 16) | (uint16_t)(int16_t)x; }

/* the pointer left the tracked window: WM_MOUSELEAVE, tracking ends */
static void track_leave(void)
{
    wwin *t = get_win(track_hwnd);
    if (t && (track_flags & TME_LEAVE)) post_win(t, (track_flags & TME_NONCLIENT) ? WM_NCMOUSELEAVE : WM_MOUSELEAVE, 0, 0);
    track_hwnd = 0;
    track_flags = 0;
}

static void h_pointer(uint32_t hwnd, int kind, int x, int y, int button, int pressed, int wheel, uint32_t time)
{
    (void)time;
    pthread_mutex_lock(&win_lock);
    wwin *top = get_win(hwnd);
    if (!top) { pthread_mutex_unlock(&win_lock); return; }
    cursor_pos = (wb_point){ top->wr.left + x, top->wr.top + y };
    wwin *hit = kind == WB_PTR_LEAVE ? NULL : hit_window(top, x, y, 0);
    ptr_hwnd = hit ? hit->hwnd : 0;
    if (kind == WB_PTR_LEAVE && hover_hwnd == hwnd) hover_hwnd = 0;
    if (track_hwnd && track_hwnd != ptr_hwnd) track_leave();
    if (track_hwnd && (kind == WB_PTR_MOTION || kind == WB_PTR_ENTER) &&
        (abs(cursor_pos.x - hover_pt.x) > 2 || abs(cursor_pos.y - hover_pt.y) > 2)) {
        hover_pt = cursor_pos;                       /* moved beyond SM_CXMOUSEHOVER: restart the hover delay */
        clock_gettime(CLOCK_MONOTONIC, &hover_since);
    }
    wwin *w = get_win(capture_hwnd) ? get_win(capture_hwnd) : hit;
    if (!w) { pthread_mutex_unlock(&win_lock); return; }
    /* client coordinates of the target (the capture may be another window) */
    int ox, oy;
    screen_origin(w, &ox, &oy);
    int cx = cursor_pos.x - ox, cy = cursor_pos.y - oy;
    queue *q = get_queue(w->tid, 1);
    if (!q) { pthread_mutex_unlock(&win_lock); return; }

    switch (kind) {
    case WB_PTR_ENTER:
        hover_hwnd = hwnd;
        __attribute__((fallthrough));
    case WB_PTR_MOTION:
        /* coalesce with an unread WM_MOUSEMOVE at the end of the queue */
        if (q->n && q->posted[q->n - 1].m.message == WM_MOUSEMOVE && q->posted[q->n - 1].m.hwnd == w->hwnd &&
            !q->posted[q->n - 1].internal) {
            q->posted[q->n - 1].m.lparam = pack_pt(cx, cy);
            q->posted[q->n - 1].m.wparam = mk_flags();
            q->posted[q->n - 1].m.pt = cursor_pos;
            wake(q);
        } else {
            post_to(q, w->hwnd, WM_MOUSEMOVE, mk_flags(), pack_pt(cx, cy));
        }
        break;
    case WB_PTR_LEAVE:
        if (hover_hwnd == hwnd) hover_hwnd = 0;
        break;
    case WB_PTR_BUTTON: {
        static const uint32_t down[] = { 0, WM_LBUTTONDOWN, WM_RBUTTONDOWN, WM_MBUTTONDOWN, WM_XBUTTONDOWN, WM_XBUTTONDOWN };
        static const uint32_t vks[] = { 0, VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2 };
        if (button < 1 || button > 5) break;
        if (pressed) keystate[vks[button]] |= 0x80; else keystate[vks[button]] &= (uint8_t)~0x80;
        if (track_hwnd) { hover_pt = cursor_pos; clock_gettime(CLOCK_MONOTONIC, &hover_since); }
        uint32_t msg = down[button] + (pressed ? 0 : 1);
        uint64_t xb = button == WB_BTN_X1 ? 1u << 16 : button == WB_BTN_X2 ? 2u << 16 : 0;   /* XBUTTON1/2 in HIWORD */
        if (pressed) {
            uint32_t t = now_ms();
            int dbl = (w->cls && (w->cls->style & CS_DBLCLKS)) && last_click_hwnd == w->hwnd && last_click_msg == msg &&
                      t - last_click_time <= 500 && abs(cursor_pos.x - last_click_pt.x) <= 2 && abs(cursor_pos.y - last_click_pt.y) <= 2;
            last_click_time = t;
            last_click_hwnd = w->hwnd;
            last_click_msg = msg;
            last_click_pt = cursor_pos;
            if (dbl) { msg += 2; last_click_hwnd = 0; }
        }
        post_to(q, w->hwnd, msg, mk_flags() | xb, pack_pt(cx, cy));
        break;
    }
    case WB_PTR_WHEEL:
    case WB_PTR_HWHEEL:
        /* to the window under the pointer (Windows 10+ default), user32 bubbles it up */
        post_to(q, w->hwnd, kind == WB_PTR_WHEEL ? WM_MOUSEWHEEL : WM_MOUSEHWHEEL,
                ((uint64_t)(uint16_t)(int16_t)wheel << 16) | mk_flags(), pack_pt(cursor_pos.x, cursor_pos.y));
        break;
    }
    pthread_mutex_unlock(&win_lock);
}

static void h_key(uint32_t hwnd, uint32_t vk, uint32_t scan, int pressed, int repeat, uint32_t ch, uint32_t time)
{
    (void)time;
    pthread_mutex_lock(&win_lock);
    wwin *w = get_win(focus_hwnd);
    if (!w || top_of(w) != get_win(hwnd)) w = get_win(hwnd);
    queue *q = w ? get_queue(w->tid, 1) : NULL;
    if (!q) { pthread_mutex_unlock(&win_lock); return; }
    int was_down = (keystate[vk] & 0x80) != 0;
    if (pressed) {
        if (!was_down) keystate[vk] ^= 1;              /* toggle state (Caps Lock & co) */
        keystate[vk] |= 0x80;
    } else {
        keystate[vk] &= (uint8_t)~0x80;
    }
    int alt = (keystate[VK_MENU] & 0x80) != 0;
    int sys = (alt && !(keystate[VK_CONTROL] & 0x80)) || vk == VK_F10 || (vk == VK_MENU);
    uint32_t msg = pressed ? (sys ? WM_SYSKEYDOWN : WM_KEYDOWN) : (sys ? WM_SYSKEYUP : WM_KEYUP);
    uint64_t lp = 1 | ((uint64_t)(scan & 0xFF) << 16) | ((scan & 0x100) ? 1u << 24 : 0) | (alt ? 1u << 29 : 0) |
                  ((pressed ? (was_down || repeat) : 1) ? 1u << 30 : 0) | (pressed ? 0 : 1u << 31);
    entry e;
    memset(&e, 0, sizeof e);
    fill_msg(&e.m, w->hwnd, msg, vk, lp);
    if (pressed && ch) {
        keychar *k = &q->chars[q->nchar++ % 16];
        k->time = e.m.time;
        k->lparam = (uint32_t)lp;
        k->vk = vk;
        k->ch = ch;
    }
    push_entry(q, &e);
    pthread_mutex_unlock(&win_lock);
}

static void h_focus(uint32_t hwnd, int gained)
{
    pthread_mutex_lock(&win_lock);
    wwin *w = get_win(hwnd);
    queue *q = w ? get_queue(w->tid, 1) : NULL;
    if (q) {
        entry e;
        memset(&e, 0, sizeof e);
        fill_msg(&e.m, hwnd, WM_NULL, 0, 0);
        e.internal = INT_FOCUS;
        e.a = gained;
        push_entry(q, &e);
    }
    if (!gained) memset(keystate, 0, sizeof keystate);   /* keys released elsewhere are never reported */
    pthread_mutex_unlock(&win_lock);
}

static const wb_gui_host host_callbacks = {
    h_configure, h_close, h_pointer, h_key, h_focus, h_popup_configure, h_popup_done, h_selection_lost,
};

/* ---------------- classes ---------------- */

static wclass *find_class(const WCHAR *name)
{
    uintptr_t v = (uintptr_t)name;
    if (v < 0x10000) {
        if (v >= CLASS_ATOM_BASE && v < CLASS_ATOM_BASE + MAX_CLASSES && classes[v - CLASS_ATOM_BASE].used)
            return &classes[v - CLASS_ATOM_BASE];
        return NULL;
    }
    for (int i = 0; i < MAX_CLASSES; i++)
        if (classes[i].used && !wcsicmp_(classes[i].name, name)) return &classes[i];
    return NULL;
}

NTSTATUS wb_NtUserRegisterClassEx(PVOID WndClassEx, PULONG Atom)
{
    const w_wndclassex *wc = WndClassEx;
    if (!wc || !Atom || wc->cbSize != sizeof *wc) return STATUS_INVALID_PARAMETER;
    if (!wc->lpszClassName || (uintptr_t)wc->lpszClassName < 0x10000 || !wc->lpszClassName[0] ||
        wlen(wc->lpszClassName) > 255 || wc->cbClsExtra < 0 || wc->cbWndExtra < 0 || wc->cbWndExtra > 40000)
        return STATUS_INVALID_PARAMETER;
    pthread_mutex_lock(&win_lock);
    NTSTATUS st = STATUS_SUCCESS;
    if (find_class(wc->lpszClassName)) { st = STATUS_OBJECT_NAME_COLLISION; goto out; }   /* ERROR_CLASS_ALREADY_EXISTS in user32 */
    int i;
    for (i = 0; i < MAX_CLASSES && classes[i].used; i++) {}
    if (i == MAX_CLASSES) { st = STATUS_NO_MEMORY; goto out; }
    wclass *c = &classes[i];
    memset(c, 0, sizeof *c);
    c->used = 1;
    memcpy(c->name, wc->lpszClassName, (size_t)(wlen(wc->lpszClassName) + 1) * sizeof(WCHAR));
    c->style = wc->style;
    c->wndproc = wc->lpfnWndProc;
    c->cls_extra = wc->cbClsExtra;
    c->wnd_extra = wc->cbWndExtra;
    c->inst = wc->hInstance;
    c->icon = wc->hIcon;
    c->cursor = wc->hCursor;
    c->brush = wc->hbrBackground;
    c->icon_sm = wc->hIconSm;
    c->menu_name = (void *)wc->lpszMenuName;
    c->extra = c->cls_extra ? calloc(1, (size_t)c->cls_extra) : NULL;
    *Atom = CLASS_ATOM_BASE + (ULONG)i;
out:
    pthread_mutex_unlock(&win_lock);
    return st;
}

NTSTATUS wb_NtUserUnregisterClass(PVOID ClassName, HANDLE Instance)
{
    (void)Instance;
    pthread_mutex_lock(&win_lock);
    wclass *c = find_class(ClassName);
    NTSTATUS st = c ? STATUS_SUCCESS : STATUS_CANNOT_FIND_CLASS;
    if (c) {
        for (int i = 1; i < MAX_WINDOWS; i++)
            if (windows[i] && windows[i]->used && windows[i]->cls == c) { st = STATUS_ACCESS_DENIED; break; }  /* ERROR_CLASS_HAS_WINDOWS */
        if (NT_SUCCESS(st)) { free(c->extra); memset(c, 0, sizeof *c); }
    }
    pthread_mutex_unlock(&win_lock);
    return st;
}

NTSTATUS wb_NtUserGetClassInfoEx(HANDLE Instance, PVOID ClassName, PVOID WndClassEx)
{
    (void)Instance;
    w_wndclassex *wc = WndClassEx;
    if (!wc) return STATUS_ACCESS_VIOLATION;
    pthread_mutex_lock(&win_lock);
    wclass *c = find_class(ClassName);
    if (c) {
        wc->style = c->style;
        wc->lpfnWndProc = c->wndproc;
        wc->cbClsExtra = c->cls_extra;
        wc->cbWndExtra = c->wnd_extra;
        wc->hInstance = c->inst;
        wc->hIcon = c->icon;
        wc->hCursor = c->cursor;
        wc->hbrBackground = c->brush;
        wc->lpszMenuName = c->menu_name;
        wc->lpszClassName = c->name;
        wc->hIconSm = c->icon_sm;
    }
    pthread_mutex_unlock(&win_lock);
    return c ? STATUS_SUCCESS : STATUS_CANNOT_FIND_CLASS;
}

/* ---------------- windows ---------------- */

NTSTATUS wb_NtUserCreateWindowEx(PVOID CreateStruct, PHANDLE Window, PVOID WndProc)
{
    w_createstruct *cs = CreateStruct;
    if (!cs || !Window || !WndProc) return STATUS_ACCESS_VIOLATION;
    pthread_mutex_lock(&win_lock);
    NTSTATUS st = STATUS_SUCCESS;
    wclass *c = find_class(cs->lpszClass);
    wwin *parent = cs->hwndParent ? get_win((uint64_t)cs->hwndParent) : NULL;
    int child = (cs->style & WS_CHILD) != 0;
    if (!c) { st = STATUS_CANNOT_FIND_CLASS; goto out; }
    if (child && !parent) { st = STATUS_INVALID_HANDLE; goto out; }       /* ERROR_TLW_WITH_WSCHILD */
    int i;
    for (i = 1; i < MAX_WINDOWS && windows[i] && windows[i]->used; i++) {}
    if (i == MAX_WINDOWS) { st = STATUS_NO_MEMORY; goto out; }
    wwin *w = windows[i] ? windows[i] : calloc(1, sizeof *w);
    if (!w) { st = STATUS_NO_MEMORY; goto out; }
    memset(w, 0, sizeof *w);
    windows[i] = w;

    /* CW_USEDEFAULT: cascade top-level windows, 0 for children */
    int x = cs->x, y = cs->y, cx = cs->cx, cy = cs->cy;
    if (x == CW_USEDEFAULT) {
        if (child) { x = 0; y = 0; }
        else { x = next_x; y = next_y; next_x = next_x >= 300 ? 100 : next_x + 26; next_y = next_y >= 300 ? 100 : next_y + 26; }
    }
    if (cx == CW_USEDEFAULT) { cx = child ? 0 : 800; cy = child ? 0 : 600; }
    if (cx < 0) cx = 0;
    if (cy < 0) cy = 0;
    cs->x = x; cs->y = y; cs->cx = cx; cs->cy = cy;

    w->used = 1;
    w->hwnd = WB_HWND_DESKTOP + (uint32_t)i * 4;
    w->cls = c;
    w->wndproc = c->wndproc;
    w->style = (uint32_t)cs->style;
    w->exstyle = cs->dwExStyle;
    if (child) w->parent = (uint32_t)(uintptr_t)cs->hwndParent;
    else if (parent) w->owner = top_of(parent)->hwnd;
    w->wr = (wb_rect){ x, y, x + cx, y + cy };
    w->tid = cur_tid();
    w->inst = cs->hInstance;
    w->id = child ? (uint64_t)cs->hMenu : 0;
    w->extra = c->wnd_extra ? calloc(1, (size_t)c->wnd_extra) : NULL;
    w->text = wdup(cs->lpszName && (uintptr_t)cs->lpszName >= 0x10000 ? cs->lpszName : NULL);
    if (!child && surface_resize(w, cx, cy) < 0) { w->used = 0; st = STATUS_NO_MEMORY; goto out; }
    if (i >= win_hi) win_hi = i + 1;
    /* new top-levels go on top; children at the bottom, so creation order is tab order */
    z_place(w, child ? (wwin *)1 : NULL);
    get_queue(w->tid, 1);
    *Window = (HANDLE)(uintptr_t)w->hwnd;
    *(void **)WndProc = w->wndproc;
out:
    pthread_mutex_unlock(&win_lock);
    return st;
}

NTSTATUS wb_NtUserDestroyWindow(HANDLE Window)
{
    pthread_mutex_lock(&win_lock);
    wwin *w = get_win((uint64_t)Window);
    if (!w) { pthread_mutex_unlock(&win_lock); return STATUS_INVALID_HANDLE; }
    uint32_t h = w->hwnd;
    void *d = w->drv;
    /* forget everything that points at it */
    for (int i = 0; i < MAX_QUEUES; i++) {
        queue *q = queues[i];
        if (!q) continue;
        size_t k = 0;
        for (size_t j = 0; j < q->n; j++) if (q->posted[j].m.hwnd != h) q->posted[k++] = q->posted[j];
        q->n = k;
        for (timer **t = &q->timers; *t;) {
            if ((*t)->hwnd == h) { timer *x = *t; *t = x->next; free(x); }
            else t = &(*t)->next;
        }
    }
    if (focus_hwnd == h) focus_hwnd = 0;
    if (active_hwnd == h) active_hwnd = 0;
    if (capture_hwnd == h) capture_hwnd = 0;
    if (hover_hwnd == h) hover_hwnd = 0;
    if (ptr_hwnd == h) ptr_hwnd = 0;
    if (track_hwnd == h) { track_hwnd = 0; track_flags = 0; }
    if (cb.owner == h) cb.owner = 0;
    if (cb.opener == h) cb.opener = 0;
    /* a visible child leaves a hole in its parent */
    wwin *p = is_child(w) && w->visible ? get_win(w->parent) : NULL;
    if (p) invalidate(p, &w->wr, 1);
    w->used = 0;
    free(w->text);
    free(w->extra);
    /* the surface: user32 may still hold a DC; keep the memory (bounded: one per window) */
    w->drv = NULL;
    pthread_mutex_unlock(&win_lock);
    if (d && drv) drv->destroy(d);
    return STATUS_SUCCESS;
}

NTSTATUS wb_NtUserGetWindowLong(HANDLE Window, LONG Index, PVOID Value)
{
    if (!Value) return STATUS_ACCESS_VIOLATION;
    pthread_mutex_lock(&win_lock);
    wwin *w = get_win((uint64_t)Window);
    NTSTATUS st = STATUS_SUCCESS;
    uint64_t v = 0;
    if (!w) st = STATUS_INVALID_HANDLE;
    else if (Index >= 0) {
        if (Index + 8 > w->cls->wnd_extra && !(Index + 4 <= w->cls->wnd_extra)) st = STATUS_INVALID_PARAMETER;
        else memcpy(&v, w->extra + Index, Index + 8 <= w->cls->wnd_extra ? 8 : 4);
    } else if (Index <= -1000) {                     /* class fields: GetClassLongPtr(index) = -1000 + index */
        int ci = Index + 1000;
        wclass *c = w->cls;
        switch (ci) {
        case -8:  v = (uint64_t)(uintptr_t)c->menu_name; break;     /* GCLP_MENUNAME */
        case -10: v = (uint64_t)(uintptr_t)c->brush; break;         /* GCLP_HBRBACKGROUND */
        case -12: v = (uint64_t)(uintptr_t)c->cursor; break;        /* GCLP_HCURSOR */
        case -14: v = (uint64_t)(uintptr_t)c->icon; break;          /* GCLP_HICON */
        case -16: v = (uint64_t)(uintptr_t)c->inst; break;          /* GCLP_HMODULE */
        case -18: v = (uint64_t)c->wnd_extra; break;                /* GCL_CBWNDEXTRA */
        case -20: v = (uint64_t)c->cls_extra; break;                /* GCL_CBCLSEXTRA */
        case -24: v = (uint64_t)(uintptr_t)c->wndproc; break;       /* GCLP_WNDPROC */
        case -26: v = c->style; break;                              /* GCL_STYLE */
        case -32: v = (uint64_t)(c - classes) + CLASS_ATOM_BASE; break;  /* GCW_ATOM */
        case -34: v = (uint64_t)(uintptr_t)c->icon_sm; break;       /* GCLP_HICONSM */
        default:
            if (ci >= 0 && ci + 4 <= c->cls_extra) memcpy(&v, c->extra + ci, ci + 8 <= c->cls_extra ? 8 : 4);
            else st = STATUS_INVALID_PARAMETER;
        }
    } else {
        switch (Index) {
        case GWLP_WNDPROC:    v = (uint64_t)(uintptr_t)w->wndproc; break;
        case GWLP_HINSTANCE:  v = (uint64_t)(uintptr_t)w->inst; break;
        case GWLP_HWNDPARENT: v = (w->style & WS_CHILD) ? w->parent : w->owner; break;
        case GWLP_ID:         v = w->id; break;
        case GWL_STYLE:       v = w->style | (w->visible ? WS_VISIBLE : 0); break;
        case GWL_EXSTYLE:     v = w->exstyle; break;
        case GWLP_USERDATA:   v = w->userdata; break;
        default:              st = STATUS_INVALID_PARAMETER;
        }
    }
    pthread_mutex_unlock(&win_lock);
    if (NT_SUCCESS(st)) memcpy(Value, &v, 8);
    return st;
}

NTSTATUS wb_NtUserSetWindowLong(HANDLE Window, LONG Index, ULONG_PTR NewValue, PVOID OldValue)
{
    pthread_mutex_lock(&win_lock);
    wwin *w = get_win((uint64_t)Window);
    NTSTATUS st = STATUS_SUCCESS;
    uint64_t old = 0;
    if (!w) st = STATUS_INVALID_HANDLE;
    else if (Index >= 0) {
        int sz = Index + 8 <= w->cls->wnd_extra ? 8 : 4;
        if (Index + sz > w->cls->wnd_extra) st = STATUS_INVALID_PARAMETER;
        else { memcpy(&old, w->extra + Index, (size_t)sz); memcpy(w->extra + Index, &NewValue, (size_t)sz); }
    } else if (Index <= -1000) {
        int ci = Index + 1000;
        wclass *c = w->cls;
        switch (ci) {
        case -10: old = (uint64_t)(uintptr_t)c->brush;   c->brush = (void *)NewValue; break;
        case -12: old = (uint64_t)(uintptr_t)c->cursor;  c->cursor = (void *)NewValue; break;
        case -14: old = (uint64_t)(uintptr_t)c->icon;    c->icon = (void *)NewValue; break;
        case -24: old = (uint64_t)(uintptr_t)c->wndproc; c->wndproc = (void *)NewValue; break;
        case -26: old = c->style; c->style = (uint32_t)NewValue; break;
        case -34: old = (uint64_t)(uintptr_t)c->icon_sm; c->icon_sm = (void *)NewValue; break;
        default:
            if (ci >= 0 && ci + 4 <= c->cls_extra) {
                int sz = ci + 8 <= c->cls_extra ? 8 : 4;
                memcpy(&old, c->extra + ci, (size_t)sz);
                memcpy(c->extra + ci, &NewValue, (size_t)sz);
            } else st = STATUS_INVALID_PARAMETER;
        }
    } else {
        switch (Index) {
        case GWLP_WNDPROC:   old = (uint64_t)(uintptr_t)w->wndproc; w->wndproc = (void *)NewValue; break;
        case GWLP_HINSTANCE: old = (uint64_t)(uintptr_t)w->inst; w->inst = (void *)NewValue; break;
        case GWLP_ID:        old = w->id; w->id = NewValue; break;
        case GWL_STYLE:      old = w->style | (w->visible ? WS_VISIBLE : 0); w->style = (uint32_t)NewValue & ~WS_VISIBLE; break;
        case GWL_EXSTYLE:    old = w->exstyle; w->exstyle = (uint32_t)NewValue; break;
        case GWLP_USERDATA:  old = w->userdata; w->userdata = NewValue; break;
        case GWLP_HWNDPARENT: old = w->owner; w->owner = (uint32_t)NewValue; break;
        default:             st = STATUS_INVALID_PARAMETER;
        }
    }
    pthread_mutex_unlock(&win_lock);
    if (NT_SUCCESS(st) && OldValue) memcpy(OldValue, &old, 8);
    return st;
}

/* Changed: bit 0 moved, bit 1 resized */
NTSTATUS wb_NtUserSetWindowPos(HANDLE Window, HANDLE After, LONG X, LONG Y, LONG Cx, LONG Cy, ULONG Flags, PULONG Changed)
{
    pthread_mutex_lock(&win_lock);
    wwin *w = get_win((uint64_t)Window);
    if (!w) { pthread_mutex_unlock(&win_lock); return STATUS_INVALID_HANDLE; }
    ULONG ch = 0;
    wb_rect r = w->wr, old = w->wr;
    if (!(Flags & SWP_NOMOVE)) { int cw = r.right - r.left, chh = r.bottom - r.top; r = (wb_rect){ X, Y, X + cw, Y + chh }; }
    if (!(Flags & SWP_NOSIZE)) { if (Cx < 0) Cx = 0; if (Cy < 0) Cy = 0; r.right = r.left + Cx; r.bottom = r.top + Cy; }
    if (r.left != w->wr.left || r.top != w->wr.top) ch |= 1;
    if (r.right - r.left != client_w(w) || r.bottom - r.top != client_h(w)) ch |= 2;
    if (!(Flags & SWP_NOZORDER)) {
        uint64_t a = (uint64_t)After;
        int64_t oz = w->z;
        if (a == HWND_TOPMOST) { w->exstyle |= WS_EX_TOPMOST; z_place(w, NULL); }
        else if (a == HWND_NOTOPMOST) { w->exstyle &= ~WS_EX_TOPMOST; z_place(w, NULL); }
        else if (a == HWND_TOP) z_place(w, NULL);
        else if (a == HWND_BOTTOM) z_place(w, (wwin *)1);
        else {
            /* below After, which must be a sibling */
            wwin *s = get_win(a);
            if (s && same_level(s, w)) z_place(w, s);
        }
        if (w->z != oz) ch |= 4;
    }
    w->wr = r;
    if ((ch & 2) && w->surf) surface_resize(w, client_w(w), client_h(w));
    if (ch & 2) invalidate(w, NULL, 1);
    if (is_child(w) && w->visible && (ch & 7)) {
        /* the parent repaints what the child uncovered; the child repaints itself */
        wwin *p = get_win(w->parent);
        if (p && (ch & 3)) invalidate(p, &old, 1);
        if (ch & 1) invalidate(w, NULL, 1);
        if (ch & 4) invalidate(w, NULL, 1);
    }
    /* a shown popup follows on screen */
    void *d = NULL;
    int px = 0, py = 0, pw = client_w(w), ph = client_h(w);
    wwin *pp = get_win(w->pop_parent);
    if ((ch & 3) && w->drv && w->drv_shown && w->drv_kind == WB_SURF_POPUP && pp) {
        d = w->drv;
        px = r.left - pp->wr.left;
        py = r.top - pp->wr.top;
    }
    pthread_mutex_unlock(&win_lock);
    if (d && drv) drv->move_popup(d, px, py, pw, ph);
    if (Changed) *Changed = ch & 3;
    return STATUS_SUCCESS;
}

NTSTATUS wb_NtUserShowWindow(HANDLE Window, LONG Cmd, PULONG WasVisible)
{
    pthread_mutex_lock(&win_lock);
    wwin *w = get_win((uint64_t)Window);
    if (!w) { pthread_mutex_unlock(&win_lock); return STATUS_INVALID_HANDLE; }
    int was = w->visible, show = Cmd != SW_HIDE;
    w->visible = show;
    if (show && !was) {
        w->has_update = 1;
        w->erase = 1;
        w->update = (wb_rect){ 0, 0, client_w(w), client_h(w) };
        if (!is_child(w)) z_place(w, NULL);         /* shown top-levels come to the front */
        else invalidate(w, NULL, 1);
    }
    if (!show && was && is_child(w)) {             /* the parent repaints the hole */
        wwin *p = get_win(w->parent);
        if (p) invalidate(p, &w->wr, 1);
    }
    int top = !is_child(w);
    uint32_t h = w->hwnd;
    char title[512];
    to_utf8(w->text, title, sizeof title);
    int cw = client_w(w), chh = client_h(w);
    void *d = w->drv;
    int state = Cmd == 3 ? WB_STATE_MAXIMIZED : (Cmd == 2 || Cmd == 6 || Cmd == 7 || Cmd == 11) ? WB_STATE_MINIMIZED :
                (Cmd == 9 || Cmd == 1) && (w->style & (WS_MAXIMIZE | WS_MINIMIZE)) ? WB_STATE_NORMAL : -1;
    if (state == WB_STATE_MINIMIZED && show) w->style |= WS_MINIMIZE;   /* Wayland does not say; a configure clears it */

    /* how it goes on screen: an owned popup hangs from its owner's surface */
    wb_surf_opts o = { WB_SURF_TOPLEVEL, NULL, 0, 0, 0 };
    int captioned = (w->style & WS_CAPTION) == WS_CAPTION;
    o.decorations = captioned && !w->custom_frame;
    wwin *own = get_win(w->owner);
    if (own) own = top_of(own);
    if (!own && (w->style & WS_POPUP) && !captioned && (w->exstyle & (WS_EX_TOOLWINDOW | WS_EX_TOPMOST)) &&
        active_hwnd != h)
        own = get_win(active_hwnd);               /* ownerless tooltips & co: the active window */
    if (own && (!own->drv || !own->drv_shown)) own = NULL;
    if (own && (w->style & WS_POPUP) && !captioned) {
        o.kind = WB_SURF_POPUP;
        o.x = w->wr.left - own->wr.left;
        o.y = w->wr.top - own->wr.top;
    } else if (own && captioned) {
        o.kind = WB_SURF_TRANSIENT;
    } else {
        own = NULL;
    }
    if (own) o.parent = own->drv;
    int recreate = d && show && !was && (w->drv_kind != o.kind || (o.kind != WB_SURF_TOPLEVEL && w->pop_parent != own->hwnd));
    if (show && !was) w->pop_parent = own ? own->hwnd : 0;
    pthread_mutex_unlock(&win_lock);
    if (WasVisible) *WasVisible = (ULONG)was;
    if (!top || (show == was && state < 0)) return STATUS_SUCCESS;

    /* the display, outside the lock: the driver waits for its event thread */
    const wb_gui_driver *g = display();
    if (!g) return STATUS_SUCCESS;                /* no display: windows still work, invisibly */
    if (show != was) {
        if (recreate) { g->destroy(d); d = NULL; }
        if (show && !d) {
            if (o.kind == WB_SURF_POPUP) { o.x = 0; o.y = 0; }
            pthread_mutex_lock(&win_lock);        /* the position may have moved meanwhile */
            w = get_win(h);
            wwin *pp = w ? get_win(w->pop_parent) : NULL;
            if (w && pp && o.kind == WB_SURF_POPUP) { o.x = w->wr.left - pp->wr.left; o.y = w->wr.top - pp->wr.top; }
            pthread_mutex_unlock(&win_lock);
            d = g->create(h, title, cw, chh, &o);
        }
        if (d) g->show(d, show);
        pthread_mutex_lock(&win_lock);
        w = get_win(h);
        if (w) {
            w->drv = d;
            w->drv_shown = show;
            if (d && show) w->drv_kind = o.kind;
            if (show && w->surf) w->surf->dirty = (wb_rect){ 0, 0, w->surf->width, w->surf->height };
            if (show && !focus_hwnd && o.kind != WB_SURF_POPUP) { focus_hwnd = h; active_hwnd = h; }
        }
        pthread_mutex_unlock(&win_lock);
    }
    if (d && state >= 0 && show) g->set_state(d, state);
    return STATUS_SUCCESS;
}

NTSTATUS wb_NtUserGetWindowRect(HANDLE Window, ULONG Which, PVOID Rect)
{
    if (!Rect) return STATUS_ACCESS_VIOLATION;
    wb_rect r = { 0, 0, 0, 0 };
    pthread_mutex_lock(&win_lock);
    NTSTATUS st = STATUS_SUCCESS;
    if ((uint64_t)Window == WB_HWND_DESKTOP) {
        wb_screen_info si;
        get_screen(&si);
        r = (wb_rect){ 0, 0, si.width, si.height };
    } else {
        wwin *w = get_win((uint64_t)Window);
        if (!w) st = STATUS_INVALID_HANDLE;
        else if (Which == WB_RECT_CLIENT) r = (wb_rect){ 0, 0, client_w(w), client_h(w) };
        else {
            /* screen coordinates: add the parents' client origins */
            r = w->wr;
            for (wwin *p = (w->style & WS_CHILD) ? get_win(w->parent) : NULL; p; p = (p->style & WS_CHILD) ? get_win(p->parent) : NULL) {
                r.left += p->wr.left; r.right += p->wr.left;
                r.top += p->wr.top;   r.bottom += p->wr.top;
            }
        }
    }
    pthread_mutex_unlock(&win_lock);
    if (NT_SUCCESS(st)) memcpy(Rect, &r, sizeof r);
    return st;
}

NTSTATUS wb_NtUserSetWindowText(HANDLE Window, PVOID Text)
{
    pthread_mutex_lock(&win_lock);
    wwin *w = get_win((uint64_t)Window);
    if (!w) { pthread_mutex_unlock(&win_lock); return STATUS_INVALID_HANDLE; }
    WCHAR *t = wdup(Text);
    free(w->text);
    w->text = t;
    char title[512];
    to_utf8(t, title, sizeof title);
    void *d = w->drv;
    pthread_mutex_unlock(&win_lock);
    if (d && drv) drv->set_title(d, title);
    return STATUS_SUCCESS;
}

NTSTATUS wb_NtUserGetWindowText(HANDLE Window, PVOID Buffer, ULONG Chars, PULONG Length)
{
    pthread_mutex_lock(&win_lock);
    wwin *w = get_win((uint64_t)Window);
    if (!w) { pthread_mutex_unlock(&win_lock); return STATUS_INVALID_HANDLE; }
    ULONG n = (ULONG)wlen(w->text);
    if (Buffer && Chars) {
        ULONG c = n < Chars - 1 ? n : Chars - 1;
        if (c) memcpy(Buffer, w->text, c * sizeof(WCHAR));
        ((WCHAR *)Buffer)[c] = 0;
        n = c;
    }
    pthread_mutex_unlock(&win_lock);
    if (Length) *Length = n;
    return STATUS_SUCCESS;
}

NTSTATUS wb_NtUserGetWindowThread(HANDLE Window, PULONG ThreadId, PULONG ProcessId)
{
    pthread_mutex_lock(&win_lock);
    wwin *w = get_win((uint64_t)Window);
    ULONG t = w ? w->tid : 0;
    pthread_mutex_unlock(&win_lock);
    if (!w) return STATUS_INVALID_HANDLE;
    if (ThreadId) *ThreadId = t;
    if (ProcessId) *ProcessId = (ULONG)getpid();
    return STATUS_SUCCESS;
}

/* ---------------- messages ---------------- */

NTSTATUS wb_NtUserPostMessage(HANDLE Window, ULONG Msg, ULONG_PTR WParam, ULONG_PTR LParam)
{
    pthread_mutex_lock(&win_lock);
    NTSTATUS st = STATUS_SUCCESS;
    if (!Window) {
        queue *q = get_queue(cur_tid(), 1);
        if (!q || post_to(q, 0, Msg, WParam, LParam) < 0) st = STATUS_NO_MEMORY;
    } else {
        wwin *w = get_win((uint64_t)Window);
        if (!w) st = STATUS_INVALID_HANDLE;
        else if (post_win(w, Msg, WParam, LParam) < 0) st = STATUS_NO_MEMORY;
    }
    pthread_mutex_unlock(&win_lock);
    return st;
}

NTSTATUS wb_NtUserPostThreadMessage(ULONG ThreadId, ULONG Msg, ULONG_PTR WParam, ULONG_PTR LParam)
{
    pthread_mutex_lock(&win_lock);
    if (ThreadId == 0 && Msg == WM_QUIT) {          /* PostQuitMessage: the quit flag of this thread */
        queue *me = get_queue(cur_tid(), 1);
        if (me) { me->quit = 1; me->quit_code = WParam; wake(me); }
        pthread_mutex_unlock(&win_lock);
        return me ? STATUS_SUCCESS : STATUS_NO_MEMORY;
    }
    queue *q = get_queue(ThreadId, ThreadId == cur_tid());
    NTSTATUS st = !q ? STATUS_INVALID_PARAMETER : post_to(q, 0, Msg, WParam, LParam) < 0 ? STATUS_NO_MEMORY : STATUS_SUCCESS;
    pthread_mutex_unlock(&win_lock);
    return st;
}

static int filter_ok(const wb_msg *m, uint64_t hwnd, ULONG min, ULONG max)
{
    if (hwnd == (uint64_t)-1) { if (m->hwnd) return 0; }
    else if (hwnd && m->hwnd != hwnd) return 0;
    if (min || max) {
        if (m->message == WM_QUIT) return 1;
        if (m->message < min || m->message > max) return 0;
    }
    return 1;
}

static int ts_before(const struct timespec *a, const struct timespec *b)
{
    return a->tv_sec < b->tv_sec || (a->tv_sec == b->tv_sec && a->tv_nsec < b->tv_nsec);
}

static void ts_add_ms(struct timespec *t, uint32_t ms)
{
    t->tv_sec += ms / 1000;
    t->tv_nsec += (long)(ms % 1000) * 1000000;
    if (t->tv_nsec >= 1000000000) { t->tv_sec++; t->tv_nsec -= 1000000000; }
}

/* internal entries are handled here: resize/focus; returns a message to deliver or 0 */
static int process_internal(queue *q, const entry *e, wb_msg *out)
{
    wwin *w = get_win(e->m.hwnd);
    if (!w) return 0;
    if (e->internal == INT_CONFIGURE) {
        int cw = e->a > 0 ? e->a : client_w(w), ch = e->b > 0 ? e->b : client_h(w);
        uint32_t st = (e->c & (WB_CFG_MAXIMIZED | WB_CFG_FULLSCREEN)) ? WS_MAXIMIZE : 0;
        int state_changed = (w->style & (WS_MAXIMIZE | WS_MINIMIZE)) != st;
        if (w->drv && drv) drv->configured(w->drv);   /* its next present acknowledges the configure */
        w->style = (w->style & ~(WS_MAXIMIZE | WS_MINIMIZE)) | st;
        if (cw == client_w(w) && ch == client_h(w) && !state_changed) return 0;
        w->wr.right = w->wr.left + cw;
        w->wr.bottom = w->wr.top + ch;
        if (w->surf) surface_resize(w, cw, ch);
        invalidate(w, NULL, 1);
        fill_msg(out, w->hwnd, WM_SIZE, st ? 2 /* SIZE_MAXIMIZED */ : 0 /* SIZE_RESTORED */, pack_pt(cw, ch));
        return 1;
    }
    if (e->internal == INT_FOCUS) {
        if (e->a) {
            uint32_t old = focus_hwnd;
            active_hwnd = w->hwnd;
            if (!focus_hwnd || top_of(get_win(focus_hwnd)) != w) focus_hwnd = w->hwnd;
            post_to(q, w->hwnd, WM_ACTIVATE, 1 /* WA_ACTIVE */, 0);
            if (focus_hwnd != old) post_to(q, focus_hwnd, WM_SETFOCUS, old, 0);
        } else {
            uint32_t f = focus_hwnd;
            if (active_hwnd == w->hwnd) active_hwnd = 0;
            if (f && top_of(get_win(f)) == w) { focus_hwnd = 0; post_to(q, f, WM_KILLFOCUS, 0, 0); }
            post_to(q, w->hwnd, WM_ACTIVATE, 0 /* WA_INACTIVE */, 0);
        }
        return 0;
    }
    return 0;
}

NTSTATUS wb_NtUserGetMessage(PVOID Msg, HANDLE Window, ULONG Min, ULONG Max, ULONG Flags, PULONG Kind)
{
    if (!Msg || !Kind) return STATUS_ACCESS_VIOLATION;
    wb_msg *out = Msg;
    uint32_t tid = cur_tid();
    uint64_t hfilter = (uint64_t)Window;
    flush_thread(tid);

    for (;;) {
        pthread_mutex_lock(&win_lock);
        queue *q = get_queue(tid, 1);
        if (!q) { pthread_mutex_unlock(&win_lock); return STATUS_NO_MEMORY; }

        /* 1. sent messages (always, whatever the filter) */
        if (q->sent_head && q->nproc < 32) {
            sent *s = q->sent_head;
            q->sent_head = s->next;
            if (!q->sent_head) q->sent_tail = NULL;
            *out = s->m;
            q->processing[q->nproc++] = s;
            *Kind = WB_MSG_SENT;
            pthread_mutex_unlock(&win_lock);
            return STATUS_SUCCESS;
        }
        /* 2. posted and input messages */
        for (size_t i = 0; i < q->n; i++) {
            entry e = q->posted[i];
            if (!e.internal && !filter_ok(&e.m, hfilter, Min, Max)) continue;
            if (e.internal && hfilter == (uint64_t)-1) continue;
            if (e.internal || (Flags & WB_GM_REMOVE)) {
                memmove(q->posted + i, q->posted + i + 1, (q->n - i - 1) * sizeof *q->posted);
                q->n--;
            }
            if (e.internal) {
                wb_msg m;
                if (!process_internal(q, &e, &m)) { i = (size_t)-1; continue; }   /* restart the scan */
                if (!filter_ok(&m, hfilter, Min, Max) || !(Flags & WB_GM_REMOVE)) {
                    /* deliver it later through the normal path */
                    entry x;
                    memset(&x, 0, sizeof x);
                    x.m = m;
                    if (q->n == q->cap) { push_entry(q, &x); }
                    else { memmove(q->posted + 1, q->posted, q->n * sizeof *q->posted); q->posted[0] = x; q->n++; }
                    i = (size_t)-1;
                    continue;
                }
                *out = m;
            } else {
                *out = e.m;
            }
            *Kind = WB_MSG_POSTED;
            pthread_mutex_unlock(&win_lock);
            return STATUS_SUCCESS;
        }
        /* 3. WM_QUIT */
        if (q->quit && hfilter != (uint64_t)-2) {
            fill_msg(out, 0, WM_QUIT, q->quit_code, 0);
            if (Flags & WB_GM_REMOVE) q->quit = 0;
            *Kind = WB_MSG_POSTED;
            pthread_mutex_unlock(&win_lock);
            return STATUS_SUCCESS;
        }
        /* 4. WM_PAINT */
        if (!(Min || Max) || (WM_PAINT >= Min && WM_PAINT <= Max)) {
            for (int i = 1; i < MAX_WINDOWS; i++) {
                wwin *w = windows[i];
                if (!w || !w->used || w->tid != tid || !w->has_update || !w->visible) continue;
                if (hfilter && hfilter != (uint64_t)-1 && w->hwnd != hfilter) continue;
                if (hfilter == (uint64_t)-1) continue;
                fill_msg(out, w->hwnd, WM_PAINT, 0, 0);
                *Kind = WB_MSG_POSTED;
                pthread_mutex_unlock(&win_lock);
                return STATUS_SUCCESS;
            }
        }
        /* 5. WM_TIMER */
        struct timespec now, next = { 0, 0 };
        int have_next = 0;
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (!(Min || Max) || (WM_TIMER >= Min && WM_TIMER <= Max)) {
            for (timer *t = q->timers; t; t = t->next) {
                if (hfilter && hfilter != (uint64_t)-1 && t->hwnd != hfilter) continue;
                if (!ts_before(&now, &t->due)) {
                    fill_msg(out, t->hwnd, WM_TIMER, t->id, (uint64_t)(uintptr_t)t->proc);
                    if (Flags & WB_GM_REMOVE) { t->due = now; ts_add_ms(&t->due, t->elapse); }
                    *Kind = WB_MSG_POSTED;
                    pthread_mutex_unlock(&win_lock);
                    return STATUS_SUCCESS;
                }
                if (!have_next || ts_before(&t->due, &next)) { next = t->due; have_next = 1; }
            }
        }
        /* TrackMouseEvent(TME_HOVER): the pointer rested long enough */
        wwin *tw = (track_flags & TME_HOVER) ? get_win(track_hwnd) : NULL;
        if (tw && tw->tid == tid) {
            struct timespec due = hover_since;
            ts_add_ms(&due, track_hover_ms);
            if (!ts_before(&now, &due)) {
                int ox, oy;
                screen_origin(tw, &ox, &oy);
                track_flags &= ~TME_HOVER;
                post_to(q, tw->hwnd, (track_flags & TME_NONCLIENT) ? 0x02A0 /* WM_NCMOUSEHOVER */ : WM_MOUSEHOVER,
                        mk_flags(), (track_flags & TME_NONCLIENT) ? pack_pt(cursor_pos.x, cursor_pos.y)
                                                                  : pack_pt(cursor_pos.x - ox, cursor_pos.y - oy));
                pthread_mutex_unlock(&win_lock);
                continue;
            }
            if (!have_next || ts_before(&due, &next)) { next = due; have_next = 1; }
        }
        if (!(Flags & WB_GM_WAIT)) {
            /* nothing ready: the queue event goes quiet, so MsgWaitForMultipleObjects
             * after an empty PeekMessage waits for something new instead of spinning */
            wb_event_signal(q->event, 0);
            pthread_mutex_unlock(&win_lock);
            return STATUS_TIMEOUT;
        }
        wb_event_signal(q->event, 0);
        wb_object *ev = q->event;
        pthread_mutex_unlock(&win_lock);
        wb_event_wait(ev, have_next ? &next : NULL);
        flush_thread(tid);
    }
}

NTSTATUS wb_NtUserReplyMessage(ULONG_PTR Result)
{
    pthread_mutex_lock(&win_lock);
    queue *q = get_queue(cur_tid(), 0);
    if (!q || !q->nproc) { pthread_mutex_unlock(&win_lock); return STATUS_INVALID_PARAMETER; }
    sent *s = q->processing[--q->nproc];
    if (s->notify) free(s);
    else { s->result = Result; s->done = 1; wake(s->from); }
    pthread_mutex_unlock(&win_lock);
    return STATUS_SUCCESS;
}

NTSTATUS wb_NtUserSendMessage(HANDLE Window, ULONG Msg, ULONG_PTR WParam, ULONG_PTR LParam, ULONG Flags,
                              PVOID Result, PVOID Incoming, PULONG Kind)
{
    if (!Kind) return STATUS_ACCESS_VIOLATION;
    uint32_t tid = cur_tid();
    pthread_mutex_lock(&win_lock);
    queue *me = get_queue(tid, 1);
    if (!me) { pthread_mutex_unlock(&win_lock); return STATUS_NO_MEMORY; }
    if (!(Flags & WB_SM_CONTINUE)) {
        wwin *w = get_win((uint64_t)Window);
        if (!w) { pthread_mutex_unlock(&win_lock); return STATUS_INVALID_HANDLE; }
        if (w->tid == tid) { *Kind = WB_SEND_LOCAL; pthread_mutex_unlock(&win_lock); return STATUS_SUCCESS; }
        queue *q = get_queue(w->tid, 1);
        sent *s = q ? calloc(1, sizeof *s) : NULL;
        if (!s) { pthread_mutex_unlock(&win_lock); return STATUS_NO_MEMORY; }
        fill_msg(&s->m, w->hwnd, Msg, WParam, LParam);
        s->notify = (Flags & WB_SM_NOTIFY) != 0;
        s->from = me;
        if (q->sent_tail) q->sent_tail->next = s; else q->sent_head = s;
        q->sent_tail = s;
        wake(q);
        if (s->notify) { *Kind = WB_SEND_DONE; if (Result) memset(Result, 0, 8); pthread_mutex_unlock(&win_lock); return STATUS_SUCCESS; }
        if (me->nwait == 32) { pthread_mutex_unlock(&win_lock); return STATUS_NO_MEMORY; }
        me->waiting[me->nwait++] = s;
    }
    if (!me->nwait) { pthread_mutex_unlock(&win_lock); return STATUS_INVALID_PARAMETER; }
    sent *s = me->waiting[me->nwait - 1];
    for (;;) {
        if (s->done) {
            me->nwait--;
            if (Result) memcpy(Result, &s->result, 8);
            free(s);
            *Kind = WB_SEND_DONE;
            pthread_mutex_unlock(&win_lock);
            return STATUS_SUCCESS;
        }
        /* while waiting, messages sent to us are processed (no deadlock between two senders) */
        if (me->sent_head && me->nproc < 32 && Incoming) {
            sent *in = me->sent_head;
            me->sent_head = in->next;
            if (!me->sent_head) me->sent_tail = NULL;
            memcpy(Incoming, &in->m, sizeof in->m);
            me->processing[me->nproc++] = in;
            *Kind = WB_SEND_INCOMING;
            pthread_mutex_unlock(&win_lock);
            return STATUS_SUCCESS;
        }
        wb_event_signal(me->event, 0);
        wb_object *ev = me->event;
        pthread_mutex_unlock(&win_lock);
        wb_event_wait(ev, NULL);
        pthread_mutex_lock(&win_lock);
    }
}

NTSTATUS wb_NtUserTranslateMessage(PVOID Msg, PULONG Posted)
{
    const wb_msg *m = Msg;
    if (!m) return STATUS_ACCESS_VIOLATION;
    ULONG posted = 0;
    if (m->message == WM_KEYDOWN || m->message == WM_SYSKEYDOWN) {
        pthread_mutex_lock(&win_lock);
        queue *q = get_queue(cur_tid(), 0);
        if (q) {
            for (int i = 0; i < 16; i++) {
                keychar *k = &q->chars[i];
                if (!k->ch || k->time != m->time || k->lparam != (uint32_t)m->lparam || k->vk != (uint32_t)m->wparam) continue;
                uint32_t c = k->ch, msg = m->message == WM_KEYDOWN ? WM_CHAR : WM_SYSCHAR;
                k->ch = 0;
                /* insert right after the current position: before later input */
                entry e[2];
                int ne = 0;
                memset(e, 0, sizeof e);
                if (c >= 0x10000) {
                    c -= 0x10000;
                    fill_msg(&e[ne++].m, m->hwnd, msg, 0xD800 | (c >> 10), m->lparam);
                    fill_msg(&e[ne++].m, m->hwnd, msg, 0xDC00 | (c & 0x3FF), m->lparam);
                } else {
                    fill_msg(&e[ne++].m, m->hwnd, msg, c, m->lparam);
                }
                for (int j = ne - 1; j >= 0; j--) {
                    if (push_entry(q, &e[j]) < 0) break;
                    memmove(q->posted + 1, q->posted, (q->n - 1) * sizeof *q->posted);
                    q->posted[0] = e[j];
                }
                posted = 1;
                break;
            }
        }
        pthread_mutex_unlock(&win_lock);
    }
    if (Posted) *Posted = posted;
    return STATUS_SUCCESS;
}

/* ---------------- painting ---------------- */

NTSTATUS wb_NtUserInvalidateRect(HANDLE Window, PVOID Rect, ULONG Erase)
{
    pthread_mutex_lock(&win_lock);
    NTSTATUS st = STATUS_SUCCESS;
    int all = !Window;                     /* NULL: every window (of the process, here) */
    for (int i = 1; i < win_hi; i++) {
        wwin *w = windows[i];
        if (!w || !w->used || (!all && w->hwnd != (uint64_t)Window)) continue;
        invalidate(w, all ? NULL : (const wb_rect *)Rect, Erase != 0);
    }
    if (!all && !get_win((uint64_t)Window)) st = STATUS_INVALID_HANDLE;
    pthread_mutex_unlock(&win_lock);
    return st;
}

NTSTATUS wb_NtUserValidateRect(HANDLE Window, PVOID Rect)
{
    pthread_mutex_lock(&win_lock);
    wwin *w = get_win((uint64_t)Window);
    if (!w) { pthread_mutex_unlock(&win_lock); return STATUS_INVALID_HANDLE; }
    const wb_rect *r = Rect;
    /* bounding-rectangle update regions: validating a part that covers it clears it */
    if (!r || (r->left <= w->update.left && r->top <= w->update.top && r->right >= w->update.right && r->bottom >= w->update.bottom)) {
        w->has_update = 0;
        w->erase = 0;
        w->update = (wb_rect){ 0, 0, 0, 0 };
    }
    pthread_mutex_unlock(&win_lock);
    return STATUS_SUCCESS;
}

NTSTATUS wb_NtUserBeginPaint(HANDLE Window, PVOID PaintStruct)
{
    w_paintstruct *ps = PaintStruct;
    if (!ps) return STATUS_ACCESS_VIOLATION;
    pthread_mutex_lock(&win_lock);
    wwin *w = get_win((uint64_t)Window);
    if (!w) { pthread_mutex_unlock(&win_lock); return STATUS_INVALID_HANDLE; }
    memset(ps, 0, sizeof *ps);
    ps->fErase = w->erase;
    ps->rcPaint = w->has_update ? w->update : (wb_rect){ 0, 0, 0, 0 };
    w->has_update = 0;
    w->erase = 0;
    w->update = (wb_rect){ 0, 0, 0, 0 };
    pthread_mutex_unlock(&win_lock);
    return STATUS_SUCCESS;
}

NTSTATUS wb_NtUserGetUpdateRect(HANDLE Window, PVOID Rect, PULONG NonEmpty)
{
    pthread_mutex_lock(&win_lock);
    wwin *w = get_win((uint64_t)Window);
    if (!w) { pthread_mutex_unlock(&win_lock); return STATUS_INVALID_HANDLE; }
    wb_rect r = w->has_update ? w->update : (wb_rect){ 0, 0, 0, 0 };
    int ne = w->has_update;
    pthread_mutex_unlock(&win_lock);
    if (Rect) memcpy(Rect, &r, sizeof r);
    if (NonEmpty) *NonEmpty = (ULONG)ne;
    return STATUS_SUCCESS;
}

NTSTATUS wb_NtUserGetSurface(HANDLE Window, PVOID Info)
{
    wb_surface_info *si = Info;
    if (!si) return STATUS_ACCESS_VIOLATION;
    pthread_mutex_lock(&win_lock);
    wwin *w = get_win((uint64_t)Window);
    if (!w) { pthread_mutex_unlock(&win_lock); return STATUS_INVALID_HANDLE; }
    wwin *top = top_of(w);
    memset(si, 0, sizeof *si);
    if (top && top->surf) {
        int ox, oy;
        origin_in_top(w, &ox, &oy);
        si->surface = top->surf;
        si->org_x = ox;
        si->org_y = oy;
        wb_rect full = { 0, 0, top->surf->width, top->surf->height };
        int n = really_visible(w) ? vis_region(w, si->clips, WB_MAX_CLIP) : 0;
        if (n < 0) {
            /* too fragmented: the bounding box of the client area (may paint over siblings) */
            wb_rect c = { ox, oy, ox + client_w(w), oy + client_h(w) };
            n = rect_intersect(&si->clips[0], &c, &full);
        }
        int k = 0;
        for (int i = 0; i < n; i++) if (rect_intersect(&si->clips[k], &si->clips[i], &full)) k++;
        si->nclip = (uint32_t)k;
        si->clip = wbr_box(si->clips, k);
    }
    pthread_mutex_unlock(&win_lock);
    return STATUS_SUCCESS;
}

NTSTATUS wb_NtUserFlushSurface(HANDLE Window)
{
    present_job j;
    int have = 0;
    pthread_mutex_lock(&win_lock);
    wwin *w = top_of(get_win((uint64_t)Window));
    if (w) have = take_present(w, &j);
    pthread_mutex_unlock(&win_lock);
    if (!w) return STATUS_INVALID_HANDLE;
    if (have) do_present(&j);
    return STATUS_SUCCESS;
}

/* ---------------- timers ---------------- */

NTSTATUS wb_NtUserSetTimer(HANDLE Window, ULONG_PTR Id, ULONG Elapse, PVOID Proc, PVOID OutId)
{
    pthread_mutex_lock(&win_lock);
    uint32_t hwnd = (uint32_t)(uintptr_t)Window;
    wwin *w = hwnd ? get_win(hwnd) : NULL;
    if (hwnd && !w) { pthread_mutex_unlock(&win_lock); return STATUS_INVALID_HANDLE; }
    queue *q = get_queue(w ? w->tid : cur_tid(), 1);
    if (!q) { pthread_mutex_unlock(&win_lock); return STATUS_NO_MEMORY; }
    if (Elapse < 10) Elapse = 10;                  /* USER_TIMER_MINIMUM */
    if (!hwnd) {                                   /* thread timer: a fresh id */
        static uint64_t next_id = 0x7FF0;
        Id = ++next_id;
    }
    timer *t;
    for (t = q->timers; t && !(t->hwnd == hwnd && t->id == Id); t = t->next) {}
    if (!t) {
        t = calloc(1, sizeof *t);
        if (!t) { pthread_mutex_unlock(&win_lock); return STATUS_NO_MEMORY; }
        t->next = q->timers;
        q->timers = t;
    }
    t->hwnd = hwnd;
    t->id = Id;
    t->elapse = Elapse;
    t->proc = Proc;
    clock_gettime(CLOCK_MONOTONIC, &t->due);
    ts_add_ms(&t->due, Elapse);
    wake(q);
    pthread_mutex_unlock(&win_lock);
    if (OutId) memcpy(OutId, &Id, 8);
    return STATUS_SUCCESS;
}

NTSTATUS wb_NtUserKillTimer(HANDLE Window, ULONG_PTR Id)
{
    pthread_mutex_lock(&win_lock);
    uint32_t hwnd = (uint32_t)(uintptr_t)Window;
    int found = 0;
    for (int i = 0; i < MAX_QUEUES && !found; i++) {
        queue *q = queues[i];
        if (!q) continue;
        for (timer **t = &q->timers; *t; t = &(*t)->next) {
            if ((*t)->hwnd == hwnd && (*t)->id == Id) {
                timer *x = *t;
                *t = x->next;
                free(x);
                found = 1;
                break;
            }
        }
        /* a WM_TIMER already queued stays only until retrieved: timers are not queued here */
    }
    pthread_mutex_unlock(&win_lock);
    return found ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

/* ---------------- thread state, input state, metrics ---------------- */

NTSTATUS wb_NtUserGetThreadState(ULONG Which, PVOID Out)
{
    if (!Out) return STATUS_ACCESS_VIOLATION;
    pthread_mutex_lock(&win_lock);
    NTSTATUS st = STATUS_SUCCESS;
    uint64_t v = 0;
    switch (Which) {
    case WB_TS_FOCUS:      v = focus_hwnd && get_win(focus_hwnd) && get_win(focus_hwnd)->tid == cur_tid() ? focus_hwnd : 0; break;
    case WB_TS_ACTIVE:     v = active_hwnd && get_win(active_hwnd) && get_win(active_hwnd)->tid == cur_tid() ? active_hwnd : 0; break;
    case WB_TS_FOREGROUND: v = active_hwnd; break;
    case WB_TS_CAPTURE:    v = capture_hwnd; break;
    case WB_TS_CURSORPOS:  memcpy(Out, &cursor_pos, sizeof cursor_pos); pthread_mutex_unlock(&win_lock); return STATUS_SUCCESS;
    case WB_TS_DESKTOP:    v = WB_HWND_DESKTOP; break;
    case WB_TS_NEXT_TIMER: {                       /* ms until this thread's next timer, ~0 = none */
        queue *q = get_queue(cur_tid(), 0);
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        v = ~(uint64_t)0;
        for (timer *t = q ? q->timers : NULL; t; t = t->next) {
            int64_t ms = (int64_t)(t->due.tv_sec - now.tv_sec) * 1000 + (t->due.tv_nsec - now.tv_nsec) / 1000000;
            if (ms < 0) ms = 0;
            if ((uint64_t)ms < v) v = (uint64_t)ms;
        }
        break;
    }
    case WB_TS_QUEUE_EVENT: {
        queue *q = get_queue(cur_tid(), 1);
        if (!q) { st = STATUS_NO_MEMORY; break; }
        if (!q->event_handle) {
            HANDLE h;
            if (NT_SUCCESS(wb_handle_alloc(q->event, &h))) q->event_handle = h;
        }
        v = (uint64_t)(uintptr_t)q->event_handle;
        break;
    }
    case WB_TS_QUEUE_STATUS: {
        queue *q = get_queue(cur_tid(), 1);
        uint32_t qs = 0;
        if (q) {
            if (q->sent_head) qs |= 0x40;                               /* QS_SENDMESSAGE */
            for (size_t i = 0; i < q->n; i++) {
                uint32_t m = q->posted[i].m.message;
                if (m >= WM_KEYDOWN && m <= 0x0109) qs |= 0x01;         /* QS_KEY */
                else if (m >= WM_MOUSEMOVE && m <= 0x020E) qs |= m == WM_MOUSEMOVE ? 0x02 : 0x04;
                else qs |= 0x08;                                        /* QS_POSTMESSAGE */
            }
            if (q->timers) qs |= 0x10;                                  /* QS_TIMER (approximate) */
            for (int i = 1; i < MAX_WINDOWS; i++)
                if (windows[i] && windows[i]->used && windows[i]->tid == q->tid && windows[i]->has_update && windows[i]->visible) { qs |= 0x20; break; }
        }
        v = qs;
        break;
    }
    default: st = STATUS_INVALID_PARAMETER;
    }
    pthread_mutex_unlock(&win_lock);
    if (NT_SUCCESS(st)) memcpy(Out, &v, 8);
    return st;
}

NTSTATUS wb_NtUserSetThreadState(ULONG Which, HANDLE Window, PHANDLE Old)
{
    pthread_mutex_lock(&win_lock);
    uint32_t h = (uint32_t)(uintptr_t)Window, old = 0;
    NTSTATUS st = STATUS_SUCCESS;
    wwin *w = h ? get_win(h) : NULL;
    if (h && !w) { pthread_mutex_unlock(&win_lock); return STATUS_INVALID_HANDLE; }
    switch (Which) {
    case WB_TS_FOCUS: {
        old = focus_hwnd;
        if (old != h) {
            focus_hwnd = h;
            wwin *o = get_win(old);
            if (o) post_win(o, WM_KILLFOCUS, h, 0);
            if (w) post_win(w, WM_SETFOCUS, old, 0);
        }
        break;
    }
    case WB_TS_ACTIVE:
    case WB_TS_FOREGROUND:
        old = active_hwnd;
        active_hwnd = w ? top_of(w)->hwnd : 0;
        break;
    case WB_TS_CAPTURE:
        old = capture_hwnd;
        capture_hwnd = h;
        break;
    default:
        st = STATUS_INVALID_PARAMETER;
    }
    pthread_mutex_unlock(&win_lock);
    if (Old) *Old = (HANDLE)(uintptr_t)old;
    return st;
}

NTSTATUS wb_NtUserGetKeyState(ULONG Vk, ULONG Async, PULONG State)
{
    (void)Async;
    if (!State) return STATUS_ACCESS_VIOLATION;
    pthread_mutex_lock(&win_lock);
    uint8_t s = keystate[Vk & 0xFF];
    if ((Vk & 0xFF) == VK_SHIFT || (Vk & 0xFF) == VK_CONTROL || (Vk & 0xFF) == VK_MENU) {}
    else if (Vk == 0xA0 || Vk == 0xA1) s = keystate[VK_SHIFT];     /* L/R variants: not tracked apart */
    else if (Vk == 0xA2 || Vk == 0xA3) s = keystate[VK_CONTROL];
    else if (Vk == 0xA4 || Vk == 0xA5) s = keystate[VK_MENU];
    pthread_mutex_unlock(&win_lock);
    *State = s;
    return STATUS_SUCCESS;
}

NTSTATUS wb_NtUserGetSystemMetrics(LONG Index, PLONG Value)
{
    if (!Value) return STATUS_ACCESS_VIOLATION;
    wb_screen_info si;
    display();
    get_screen(&si);
    int sw = si.width, sh = si.height;
    LONG v;
    switch (Index) {
    case 0: case 16: case 61: case 78: v = sw; break;            /* SM_CXSCREEN, CXFULLSCREEN, CXMAXIMIZED, CXVIRTUALSCREEN */
    case 1: case 62: case 79: v = sh; break;                     /* SM_CYSCREEN, CYMAXIMIZED, CYVIRTUALSCREEN */
    case 17: v = sh - 23; break;                                 /* SM_CYFULLSCREEN */
    case 2: case 3: case 9: case 10: case 20: case 21: v = 17; break;   /* scroll bars and thumbs */
    case 4: v = 23; break;                                       /* SM_CYCAPTION */
    case 5: case 6: v = 1; break;                                /* SM_CXBORDER, SM_CYBORDER */
    case 7: case 8: v = 3; break;                                /* SM_CXDLGFRAME */
    case 11: case 12: case 13: case 14: case 38: case 39: v = 32; break;  /* icons, cursors, icon spacing (approx.) */
    case 15: v = 20; break;                                      /* SM_CYMENU */
    case 19: v = 1; break;                                       /* SM_MOUSEPRESENT */
    case 28: v = 136; break;                                     /* SM_CXMIN */
    case 29: v = 39; break;                                      /* SM_CYMIN */
    case 30: case 31: v = 22; break;                             /* SM_CXSIZE, SM_CYSIZE */
    case 32: case 33: v = 8; break;                              /* SM_CXFRAME, SM_CYFRAME (sizing frame + padding) */
    case 34: v = 136; break;                                     /* SM_CXMINTRACK */
    case 35: v = 39; break;                                      /* SM_CYMINTRACK */
    case 36: case 37: v = 4; break;                              /* SM_CXDOUBLECLK, SM_CYDOUBLECLK */
    case 43: v = 3; break;                                       /* SM_CMOUSEBUTTONS */
    case 49: case 50: v = 16; break;                             /* SM_CXSMICON, SM_CYSMICON */
    case 75: v = 1; break;                                       /* SM_MOUSEWHEELPRESENT */
    case 76: case 77: v = 0; break;                              /* SM_XVIRTUALSCREEN, SM_YVIRTUALSCREEN */
    case 80: v = 1; break;                                       /* SM_CMONITORS */
    case 81: v = 1; break;                                       /* SM_SAMEDISPLAYFORMAT */
    case 92: v = 4; break;                                       /* SM_CXPADDEDBORDER */
    default: v = 0; break;
    }
    *Value = v;
    return STATUS_SUCCESS;
}

/* ---------------- text (gdi32) ---------------- */

static int to_utf32(const WCHAR *s, ULONG n, uint32_t *out)
{
    int k = 0;
    for (ULONG i = 0; i < n; i++) {
        uint32_t c = s[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < n && s[i + 1] >= 0xDC00 && s[i + 1] < 0xE000) {
            c = 0x10000 + ((c - 0xD800) << 10) + (s[i + 1] - 0xDC00);
            i++;
        }
        out[k++] = c;
    }
    return k;
}

NTSTATUS wb_NtGdiWbFontMetrics(PVOID FontReq, PVOID Metrics)
{
    const wb_gui_driver *g = gui_driver();
    if (!g) return STATUS_NOT_SUPPORTED;
    return g->font_metrics(FontReq, Metrics) == 0 ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}

NTSTATUS wb_NtGdiWbTextExtent(PVOID FontReq, PVOID Text, ULONG Count, PVOID Advances, PLONG Total)
{
    const wb_gui_driver *g = gui_driver();
    if (!g) return STATUS_NOT_SUPPORTED;
    if (Count > 65536) return STATUS_INVALID_PARAMETER;
    uint32_t *u = malloc((Count ? Count : 1) * sizeof *u);
    int *adv = malloc((Count ? Count : 1) * sizeof *adv);
    if (!u || !adv) { free(u); free(adv); return STATUS_NO_MEMORY; }
    int n = to_utf32(Text, Count, u);
    int total = g->text_extent(FontReq, u, n, adv);
    if (Advances) {
        /* per UTF-16 unit: a surrogate pair's advance goes on its first unit */
        int32_t *out = Advances;
        const WCHAR *s = Text;
        for (ULONG i = 0, k = 0; i < Count; i++) {
            int pair = s[i] >= 0xD800 && s[i] < 0xDC00 && i + 1 < Count && s[i + 1] >= 0xDC00 && s[i + 1] < 0xE000;
            out[i] = (int32_t)k < n ? adv[k] : 0;
            if (pair) out[++i] = 0;
            k++;
        }
    }
    free(u);
    free(adv);
    if (total < 0) return STATUS_UNSUCCESSFUL;
    if (Total) *Total = total;
    return STATUS_SUCCESS;
}

NTSTATUS wb_NtGdiWbTextRender(PVOID FontReq, PVOID Text, ULONG Count, PVOID Bitmap, ULONG Width, ULONG Height)
{
    const wb_gui_driver *g = gui_driver();
    if (!g) return STATUS_NOT_SUPPORTED;
    if (Count > 65536 || !Bitmap || Width > 16384 || Height > 4096) return STATUS_INVALID_PARAMETER;
    uint32_t *u = malloc((Count ? Count : 1) * sizeof *u);
    if (!u) return STATUS_NO_MEMORY;
    int n = to_utf32(Text, Count, u);
    int r = g->text_render(FontReq, u, n, Bitmap, (int)Width, (int)Height);
    free(u);
    return r == 0 ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}

/* ---------------- 7b: z-order, hit-test, input, clipboard, screen ---------------- */

/* GetWindow: z-order relatives (first = topmost); Window = desktop for the top-levels */
NTSTATUS wb_NtUserWbGetRelative(HANDLE Window, ULONG Cmd, PHANDLE Result)
{
    if (!Result) return STATUS_ACCESS_VIOLATION;
    pthread_mutex_lock(&win_lock);
    uint64_t h = (uint64_t)Window;
    int desk = h == WB_HWND_DESKTOP || h == 0;
    wwin *w = desk ? NULL : get_win(h);
    if (!desk && !w) { pthread_mutex_unlock(&win_lock); return STATUS_INVALID_HANDLE; }
    wwin *best = NULL;
    int child_level = 0, self = 0;
    uint32_t parent = 0;
    if (Cmd == WB_REL_OWNER) {
        best = w ? get_win(w->owner) : NULL;
        Cmd = 99;
    } else if (Cmd == WB_REL_CHILD) {
        child_level = w != NULL;               /* the desktop's children are the top-levels */
        parent = w ? w->hwnd : 0;
        Cmd = WB_REL_FIRST;
    } else if (w) {
        child_level = is_child(w);
        parent = parent_of(w);
        self = 1;                              /* FIRST/LAST among w's siblings include w */
    } else {
        Cmd = 99;                              /* the desktop has no siblings */
    }
    if (Cmd <= WB_REL_PREV) {
        for (int i = 1; i < win_hi; i++) {
            wwin *s = windows[i];
            if (!s || !s->used || is_child(s) != child_level || parent_of(s) != parent) continue;
            if (s == w && !(self && (Cmd == WB_REL_FIRST || Cmd == WB_REL_LAST))) continue;
            int ok = Cmd == WB_REL_FIRST ? (!best || s->z > best->z) :
                     Cmd == WB_REL_LAST  ? (!best || s->z < best->z) :
                     Cmd == WB_REL_NEXT  ? (s->z < w->z && (!best || s->z > best->z)) :
                                           (s->z > w->z && (!best || s->z < best->z));
            if (ok) best = s;
        }
    }
    *Result = best ? (HANDLE)(uintptr_t)best->hwnd : NULL;
    pthread_mutex_unlock(&win_lock);
    return STATUS_SUCCESS;
}

/* WindowFromPoint (screen coordinates, the deepest window) or
 * ChildWindowFromPointEx (WB_WFP_CHILDREN: Parent's client coordinates) */
NTSTATUS wb_NtUserWbWindowFromPoint(LONG X, LONG Y, HANDLE Parent, HANDLE Skip, ULONG Flags, PHANDLE Result)
{
    if (!Result) return STATUS_ACCESS_VIOLATION;
    pthread_mutex_lock(&win_lock);
    uint32_t skip = (uint32_t)(uintptr_t)Skip;
    wwin *r = NULL;
    if (Flags & WB_WFP_CHILDREN) {
        wwin *p = get_win((uint64_t)Parent);
        if (!p) { pthread_mutex_unlock(&win_lock); return STATUS_INVALID_HANDLE; }
        if (X >= 0 && Y >= 0 && X < client_w(p) && Y < client_h(p)) {
            r = child_at(p, X, Y, Flags, skip);
            if (!r) r = p;
        }
    } else {
        wwin *top = NULL;
        for (int i = 1; i < win_hi; i++) {
            wwin *t = windows[i];
            if (!t || !t->used || is_child(t) || !t->visible || t->hwnd == skip) continue;
            if (X < t->wr.left || X >= t->wr.right || Y < t->wr.top || Y >= t->wr.bottom) continue;
            /* topmost windows first, then z */
            int tt = (t->exstyle & WS_EX_TOPMOST) != 0, bt = top && (top->exstyle & WS_EX_TOPMOST);
            if (!top || tt > bt || (tt == bt && t->z > top->z)) top = t;
        }
        r = top;
        if (top && !(Flags & WB_WFP_TOPLEVEL)) r = hit_window(top, X - top->wr.left, Y - top->wr.top, skip);
    }
    *Result = r ? (HANDLE)(uintptr_t)r->hwnd : NULL;
    pthread_mutex_unlock(&win_lock);
    return STATUS_SUCCESS;
}

NTSTATUS wb_NtUserWbSetCursor(PVOID Cursor)
{
    wb_cursor c;
    if (Cursor) memcpy(&c, Cursor, sizeof c);
    else memset(&c, 0, sizeof c);
    pthread_mutex_lock(&win_lock);
    int same = c.id && c.id == cursor_id;
    cursor_id = c.id;
    int ok = display_state > 0;
    pthread_mutex_unlock(&win_lock);
    if (!same && ok) drv->set_cursor(&c);   /* the driver copies the pixels before returning */
    return STATUS_SUCCESS;
}

/* interactive move (Edges 0) or resize (xdg resize edges) driven by the compositor */
NTSTATUS wb_NtUserWbBeginMoveSize(HANDLE Window, ULONG Edges)
{
    pthread_mutex_lock(&win_lock);
    wwin *w = top_of(get_win((uint64_t)Window));
    void *d = w && w->drv_shown && w->drv_kind != WB_SURF_POPUP ? w->drv : NULL;
    if (w) {
        keystate[VK_LBUTTON] &= (uint8_t)~0x80;   /* the compositor eats the release */
        capture_hwnd = 0;
    }
    pthread_mutex_unlock(&win_lock);
    if (!w) return STATUS_INVALID_HANDLE;
    if (d && drv) drv->begin_move(d, (int)Edges);
    return STATUS_SUCCESS;
}

static void cb_free_all(void)
{
    for (int i = 0; i < cb.n; i++) free(cb.items[i].data);
    cb.n = 0;
}

static cb_item *cb_find(uint32_t format)
{
    for (int i = 0; i < cb.n; i++) if (cb.items[i].format == format) return &cb.items[i];
    return NULL;
}

/* the selection of another client: fetch it as CF_UNICODETEXT; called with
 * win_lock held, drops it meanwhile (the transfer may take a while) */
static void cb_fetch_foreign(void)
{
    if (!cb.foreign || display_state <= 0) return;
    uint32_t seq = cb.seq;
    pthread_mutex_unlock(&win_lock);
    size_t len = 0;
    char *s = drv->get_selection(&len);
    WCHAR *u = NULL;
    int n = -1;
    if (s) {
        u = malloc((len + 1) * sizeof(WCHAR) * 2);
        if (u) n = wb_utf8_to_utf16(s, u, (len + 1) * 2);
    }
    free(s);
    pthread_mutex_lock(&win_lock);
    if (cb.seq != seq || !cb.foreign) { free(u); return; }
    cb.foreign = 0;
    if (n < 0) { free(u); return; }
    cb_free_all();
    cb.items[0] = (cb_item){ 13 /* CF_UNICODETEXT */, (uint32_t)(n + 1) * sizeof(WCHAR), (uint8_t *)u };
    cb.n = 1;
}

NTSTATUS wb_NtUserWbClipboard(ULONG Op, HANDLE Window, ULONG Format, PVOID Data, ULONG Size, PULONG Out)
{
    uint32_t hwnd = (uint32_t)(uintptr_t)Window, tid = cur_tid();
    NTSTATUS st = STATUS_SUCCESS;
    ULONG out = 0;
    char *publish = NULL;
    size_t publish_len = 0;
    pthread_mutex_lock(&win_lock);
    switch (Op) {
    case WB_CB_OPEN:
        if (cb.open && cb.opener_tid != tid) { st = STATUS_ACCESS_DENIED; break; }
        cb.open = 1;
        cb.opener = hwnd;
        cb.opener_tid = tid;
        break;
    case WB_CB_CLOSE:
        if (!cb.open || cb.opener_tid != tid) { st = STATUS_ACCESS_DENIED; break; }
        cb.open = 0;
        cb.opener = 0;
        if (cb.dirty) {
            /* text goes to the Wayland selection */
            cb.dirty = 0;
            cb_item *t = cb_find(13);
            if (t && t->size >= 2) {
                size_t nch = t->size / 2;
                const WCHAR *ws = (const WCHAR *)t->data;
                while (nch && !ws[nch - 1]) nch--;
                publish = malloc(nch * 3 + 1);
                if (publish) {
                    int r = wb_utf16_to_utf8(ws, nch, publish, nch * 3 + 1);
                    if (r < 0) { free(publish); publish = NULL; }
                    else publish_len = (size_t)r;
                }
            }
        }
        break;
    case WB_CB_EMPTY:
        if (!cb.open || cb.opener_tid != tid) { st = STATUS_ACCESS_DENIED; break; }
        {
            wwin *o = get_win(cb.owner);
            if (o && cb.owner != cb.opener) post_win(o, WM_DESTROYCLIPBOARD, 0, 0);
        }
        cb_free_all();
        cb.owner = cb.opener;
        cb.foreign = 0;
        cb.seq++;
        cb.dirty = 1;
        break;
    case WB_CB_SET: {
        if (!cb.open || cb.opener_tid != tid) { st = STATUS_ACCESS_DENIED; break; }
        if (Size > (64u << 20)) { st = STATUS_INVALID_PARAMETER; break; }
        uint8_t *copy = NULL;
        if (Data && Size) {
            copy = malloc(Size);
            if (!copy) { st = STATUS_NO_MEMORY; break; }
            memcpy(copy, Data, Size);
        }
        cb_item *it = cb_find(Format);
        if (!it) {
            if (cb.n == 32) { free(copy); st = STATUS_NO_MEMORY; break; }
            it = &cb.items[cb.n++];
            it->format = Format;
        } else {
            free(it->data);
        }
        it->data = copy;
        it->size = copy ? Size : 0;
        cb.seq++;
        cb.dirty = 1;
        break;
    }
    case WB_CB_GET: {
        cb_fetch_foreign();
        cb_item *it = cb_find(Format);
        if (!it || !it->data) { st = STATUS_OBJECT_NAME_NOT_FOUND; break; }
        out = it->size;
        if (!Data || Size < it->size) { st = STATUS_BUFFER_TOO_SMALL; break; }
        memcpy(Data, it->data, it->size);
        break;
    }
    case WB_CB_HAS:
        if (cb.foreign && (Format == 13 || Format == 1 || Format == 7)) cb_fetch_foreign();
        out = cb_find(Format) != NULL;
        break;
    case WB_CB_FORMATS:
        cb_fetch_foreign();
        out = (ULONG)cb.n;
        if (Data) for (int i = 0; i < cb.n && (ULONG)i < Size; i++) ((ULONG *)Data)[i] = cb.items[i].format;
        break;
    case WB_CB_SEQ:    out = cb.seq; break;
    case WB_CB_OWNER:  out = cb.owner; break;
    case WB_CB_OPENER: out = cb.open ? cb.opener : 0; break;
    default:           st = STATUS_INVALID_PARAMETER;
    }
    int ok = display_state > 0;
    pthread_mutex_unlock(&win_lock);
    if (publish) {
        if (ok) drv->set_selection(publish, publish_len);
        free(publish);
    }
    if (Out) *Out = out;
    return st;
}

NTSTATUS wb_NtUserWbSetLayered(HANDLE Window, ULONG Flags, ULONG Key, ULONG Alpha)
{
    pthread_mutex_lock(&win_lock);
    wwin *w = get_win((uint64_t)Window);
    if (!w) { pthread_mutex_unlock(&win_lock); return STATUS_INVALID_HANDLE; }
    w->lflags = Flags;
    /* COLORREF 0x00BBGGRR -> pixel 0x00RRGGBB */
    w->lkey = ((Key & 0xFF) << 16) | (Key & 0xFF00) | ((Key >> 16) & 0xFF);
    w->lalpha = Alpha > 255 ? 255 : Alpha;
    if (w->surf) {
        w->surf->alpha = (Flags & WB_LAYERED_ON) && (Flags & WB_LAYERED_PIXEL);
        w->surf->dirty = (wb_rect){ 0, 0, w->surf->width, w->surf->height };
    }
    pthread_mutex_unlock(&win_lock);
    return STATUS_SUCCESS;
}

NTSTATUS wb_NtUserWbGetScreenInfo(PVOID Info)
{
    if (!Info) return STATUS_ACCESS_VIOLATION;
    wb_screen_info si;
    display();
    get_screen(&si);
    memcpy(Info, &si, sizeof si);
    return STATUS_SUCCESS;
}

static int is_descendant(wwin *w, uint32_t of)
{
    for (; w; w = is_child(w) ? get_win(w->parent) : NULL) if (w->hwnd == of) return 1;
    return 0;
}

/* SetParent: Parent 0 or the desktop makes a top-level */
NTSTATUS wb_NtUserWbSetParent(HANDLE Window, HANDLE Parent, PHANDLE Old)
{
    pthread_mutex_lock(&win_lock);
    wwin *w = get_win((uint64_t)Window);
    uint64_t ph = (uint64_t)Parent == WB_HWND_DESKTOP ? 0 : (uint64_t)Parent;
    wwin *p = ph ? get_win(ph) : NULL;
    if (!w || (ph && !p)) { pthread_mutex_unlock(&win_lock); return STATUS_INVALID_HANDLE; }
    if (p && is_descendant(p, w->hwnd)) { pthread_mutex_unlock(&win_lock); return STATUS_INVALID_PARAMETER; }
    uint32_t old = is_child(w) ? w->parent : WB_HWND_DESKTOP;
    int sx, sy;
    screen_origin(w, &sx, &sy);
    int cw = client_w(w), ch = client_h(w);
    if (is_child(w) && w->visible) {
        wwin *op = get_win(w->parent);
        if (op) invalidate(op, &w->wr, 1);
    }
    void *d = NULL;
    if (p) {
        /* becomes a child: keeps its place on screen, its own surface goes away */
        int px, py;
        screen_origin(p, &px, &py);
        w->style |= WS_CHILD;
        w->parent = p->hwnd;
        w->wr = (wb_rect){ sx - px, sy - py, sx - px + cw, sy - py + ch };
        d = w->drv;
        w->drv = NULL;
        w->drv_shown = 0;
    } else {
        if (surface_resize(w, cw, ch) < 0) { pthread_mutex_unlock(&win_lock); return STATUS_NO_MEMORY; }
        w->style &= ~WS_CHILD;
        w->parent = 0;
        w->wr = (wb_rect){ sx, sy, sx + cw, sy + ch };
    }
    z_place(w, NULL);
    invalidate(w, NULL, 1);
    int show_top = !p && w->visible;
    if (show_top) w->visible = 0;                  /* ShowWindow below maps it */
    pthread_mutex_unlock(&win_lock);
    if (d && drv) drv->destroy(d);
    if (show_top) wb_NtUserShowWindow(Window, 5 /* SW_SHOW */, NULL);
    if (Old) *Old = (HANDLE)(uintptr_t)old;
    return STATUS_SUCCESS;
}

/* Custom: the app draws its own frame in the client area (WM_NCCALCSIZE made client = window) */
NTSTATUS wb_NtUserWbSetFrame(HANDLE Window, ULONG Custom)
{
    pthread_mutex_lock(&win_lock);
    wwin *w = get_win((uint64_t)Window);
    if (!w) { pthread_mutex_unlock(&win_lock); return STATUS_INVALID_HANDLE; }
    int changed = w->custom_frame != (Custom != 0);
    w->custom_frame = Custom != 0;
    void *d = changed && w->drv && w->drv_kind != WB_SURF_POPUP ? w->drv : NULL;
    int deco = (w->style & WS_CAPTION) == WS_CAPTION && !w->custom_frame;
    pthread_mutex_unlock(&win_lock);
    if (d && drv) drv->set_decorations(d, deco);
    return STATUS_SUCCESS;
}

typedef struct { uint32_t cbSize, dwFlags; uint64_t hwndTrack; uint32_t dwHoverTime, pad; } w_trackmouseevent;
_Static_assert(sizeof(w_trackmouseevent) == 24, "TRACKMOUSEEVENT");

NTSTATUS wb_NtUserWbTrackMouseEvent(PVOID Tme)
{
    w_trackmouseevent *t = Tme;
    if (!t) return STATUS_ACCESS_VIOLATION;
    if (t->cbSize != sizeof *t) return STATUS_INVALID_PARAMETER;
    pthread_mutex_lock(&win_lock);
    NTSTATUS st = STATUS_SUCCESS;
    if (t->dwFlags & TME_QUERY) {
        t->dwFlags = track_flags;
        t->hwndTrack = track_hwnd;
        t->dwHoverTime = track_hover_ms;
    } else if (t->dwFlags & TME_CANCEL) {
        if (track_hwnd == t->hwndTrack) {
            track_flags &= ~(t->dwFlags & (TME_HOVER | TME_LEAVE));
            if (!(track_flags & (TME_HOVER | TME_LEAVE))) { track_hwnd = 0; track_flags = 0; }
        }
    } else {
        wwin *w = get_win(t->hwndTrack);
        if (!w) st = STATUS_INVALID_HANDLE;
        else if (ptr_hwnd != w->hwnd) {
            /* not under the pointer: leave right away */
            if (t->dwFlags & TME_LEAVE) post_win(w, (t->dwFlags & TME_NONCLIENT) ? WM_NCMOUSELEAVE : WM_MOUSELEAVE, 0, 0);
        } else {
            if (track_hwnd != w->hwnd) track_flags = 0;
            track_hwnd = w->hwnd;
            track_flags |= t->dwFlags & (TME_HOVER | TME_LEAVE | TME_NONCLIENT);
            if (t->dwFlags & TME_HOVER) {
                track_hover_ms = t->dwHoverTime == 0xFFFFFFFFu || !t->dwHoverTime ? 400 : t->dwHoverTime;
                hover_pt = cursor_pos;
                clock_gettime(CLOCK_MONOTONIC, &hover_since);
                queue *q = get_queue(w->tid, 0);
                if (q) wake(q);
            }
        }
    }
    pthread_mutex_unlock(&win_lock);
    return st;
}

NTSTATUS wb_NtUserWbSetWindowState(HANDLE Window, ULONG State)
{
    if (State > WB_STATE_FULLSCREEN) return STATUS_INVALID_PARAMETER;
    pthread_mutex_lock(&win_lock);
    wwin *w = top_of(get_win((uint64_t)Window));
    void *d = w && w->drv_shown && w->drv_kind != WB_SURF_POPUP ? w->drv : NULL;
    pthread_mutex_unlock(&win_lock);
    if (!w) return STATUS_INVALID_HANDLE;
    if (d && drv) drv->set_state(d, (int)State);
    return STATUS_SUCCESS;
}
