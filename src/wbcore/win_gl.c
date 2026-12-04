/* win_gl.c - NtWbUnixCall and the window-system half of OpenGL
 * (phases 7c-5, 7c-6)
 *
 * opengl32.dll's GL entry points go straight to the GUI driver
 * (WB_UNIX_GL); its wgl* calls come here (WB_UNIX_WGL). The host owns what
 * WGL ties to windows and threads:
 *
 *   - the pixel format of a window (set once, kept for the window's life);
 *   - its default framebuffer, made on the first wglMakeCurrent: on Wayland
 *     a wl_subsurface of the top-level (EGL presents it), otherwise a
 *     pbuffer read back into the window's pixels on SwapBuffers;
 *   - HGLRC handles (a table of EGL contexts) and each thread's current
 *     context and DC.
 *
 * Resizes. A window that moves or changes size marks every GL window
 * stale. The thread that has one current brings its framebuffer to the new
 * size right away when it caused the change (SetWindowPos from a WM_SIZE
 * handler), or at its next GetMessage/PeekMessage, SwapBuffers or
 * wglMakeCurrent: the first frame drawn after WM_SIZE already has the new
 * size. While a subsurface waits for that frame, the top-level holds its
 * own present back (gl_waiting, at most 100 ms), so both reach the
 * compositor in one commit.
 *
 * Lock order: gl_lock, then win_lock.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define _GNU_SOURCE
#include "win_private.h"
#include "wb/glinfo.h"
#include "wb/vkinfo.h"
#include "wb/cryptinfo.h"
#include "wb/audioinfo.h"
#include "wb/shellinfo.h"
#include "wb/dwriteinfo.h"

#define ERROR_INVALID_HANDLE        6
#define ERROR_INVALID_PARAMETER     87
#define ERROR_BUSY                  170
#define ERROR_INVALID_PIXEL_FORMAT  2000
#define ERROR_INVALID_OPERATION     4317
#define ERROR_INVALID_VERSION_ARB   0x2095

#define MAX_GL_WINDOWS  256
#define MAX_GL_CONTEXTS 1024
#define GL_WAIT_MS      100

typedef struct {
    uint32_t hwnd;                 /* 0: free */
    int      format, alpha, depth, stencil, samples;
    void    *surf;                 /* driver framebuffer, NULL until first made current */
    int      kind;                 /* WB_GLSURF_* */
    void    *parent;               /* the top-level's driver surface it was made for */
    int      w, h, x, y, scale, pw, ph;   /* size, place in the top-level, the top-level's scale and size */
    int      users;                /* threads with it current */
    int      interval;             /* swap interval (applied with WB_GL_VSYNC=1) */
    uint32_t top;                  /* top-level HWND (gl_waiting reads it without the lock) */
    int      stale;                /* moved or resized since the framebuffer was placed */
    int64_t  waiting_ms;           /* subsurface resized, its frame not swapped yet (0: none) */
} gl_window;

typedef struct {
    void    *ctx;                  /* NULL: free slot */
    uint32_t owner_tid;            /* the thread it is current on, 0: none */
    int      major, minor, profile, flags;
} gl_context;

static pthread_mutex_t gl_lock = PTHREAD_MUTEX_INITIALIZER;
static gl_window gl_windows[MAX_GL_WINDOWS];
static gl_context gl_contexts[MAX_GL_CONTEXTS];      /* HGLRC = index + 1 */
static int gl_used;                                   /* a pixel format was ever set */

static __thread uint32_t cur_rc;
static __thread uint64_t cur_hdc;
static __thread uint32_t cur_hwnd;

static int64_t mono_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static int egl(uint32_t op, void *p)
{
    const wb_gui_driver *d = gui_driver();
    return d ? d->unix_call(WB_UNIX_EGL, op, p) : -1;
}

static gl_window *find_window(uint32_t hwnd)
{
    for (int i = 0; i < MAX_GL_WINDOWS; i++) if (gl_windows[i].hwnd && gl_windows[i].hwnd == hwnd) return &gl_windows[i];
    return NULL;
}

static gl_context *get_rc(uint32_t rc)
{
    return rc && rc <= MAX_GL_CONTEXTS && gl_contexts[rc - 1].ctx ? &gl_contexts[rc - 1] : NULL;
}

/* where a window's 3D surface goes now: size, place in its top-level, the
 * top-level's driver surface (NULL: not shown), scale and client size */


placement place_of(uint32_t hwnd)
{
    placement p = { 0 };
    pthread_mutex_lock(&win_lock);
    wwin *w = get_win(hwnd), *t = w ? top_of(w) : NULL;
    if (w && t) {
        p.ok = 1;
        p.w = client_w(w) > 0 ? client_w(w) : 1;
        p.h = client_h(w) > 0 ? client_h(w) : 1;
        origin_in_top(w, &p.x, &p.y);
        /* a hidden window, or the child of a hidden one, shows nothing: put it
         * wholly above-left of the client area, which parks the subsurface off
         * screen. Qt keeps a hidden GL helper window at (0,0); its blank frame
         * covered the File and Plugins menus in Roblox Studio. */
        for (wwin *c = w; c; c = is_child(c) ? get_win(c->parent) : NULL)
            if (!c->visible) { p.x = -p.w; p.y = -p.h; break; }
        p.top = t->hwnd;
        p.parent = t->drv && t->drv_shown ? t->drv : NULL;
        p.scale = (int)render_scale(t);
        p.pw = client_w(t);
        p.ph = client_h(t);
    }
    pthread_mutex_unlock(&win_lock);
    return p;
}

/* bring the window's framebuffer to its window's size and place; gl_lock held.
 * *recreated: a new driver surface (whoever has it current must make it current again) */
static int ensure_surface(gl_window *gw, int *recreated)
{
    *recreated = 0;
    placement p = place_of(gw->hwnd);
    if (!p.ok) return -1;
    __atomic_store_n(&gw->stale, 0, __ATOMIC_RELAXED);
    gw->top = p.top;
    int resized = p.w != gw->w || p.h != gw->h;
    if (gw->surf && gw->kind == WB_GLSURF_SUBSURFACE && gw->parent == p.parent) {
        if (resized || p.x != gw->x || p.y != gw->y || p.scale != gw->scale || p.pw != gw->pw || p.ph != gw->ph) {
            wb_egl_surface s = { gw->surf, p.w, p.h, 0, 0, 0, 0, p.parent, p.x, p.y, p.scale, p.pw, p.ph, 0 };
            egl(WB_EGL_PLACE_SURFACE, &s);
            if (resized || p.pw != gw->pw || p.ph != gw->ph) __atomic_store_n(&gw->waiting_ms, mono_ms(), __ATOMIC_RELEASE);
        }
    } else if (!gw->surf || resized || gw->parent != p.parent) {
        wb_egl_surface s = { NULL, p.w, p.h, gw->alpha, gw->depth, gw->stencil, gw->samples,
                             p.parent, p.x, p.y, p.scale, p.pw, p.ph, 0 };
        if (egl(WB_EGL_CREATE_SURFACE, &s) < 0) return -1;
        if (gw->surf) {
            wb_egl_surface old = { gw->surf, 0, 0, 0, 0, 0, 0, NULL, 0, 0, 0, 0, 0, 0 };
            egl(WB_EGL_DESTROY_SURFACE, &old);   /* EGL keeps it alive while current */
        }
        gw->surf = s.surf;
        gw->kind = s.kind;
        gw->parent = p.parent;
        *recreated = 1;
        if (gw->kind == WB_GLSURF_SUBSURFACE) __atomic_store_n(&gw->waiting_ms, mono_ms(), __ATOMIC_RELEASE);
    }
    gw->w = p.w; gw->h = p.h; gw->x = p.x; gw->y = p.y;
    gw->scale = p.scale; gw->pw = p.pw; gw->ph = p.ph;
    return 0;
}

/* this thread's current window: up to date with its window; gl_lock held */
static void sync_current(void)
{
    if (!cur_rc) return;
    gl_window *gw = find_window(cur_hwnd);
    gl_context *gc = get_rc(cur_rc);
    if (!gw || !gc) return;
    int recreated;
    if (ensure_surface(gw, &recreated) == 0 && recreated) {
        wb_egl_current c = { gc->ctx, gw->surf };
        egl(WB_EGL_MAKE_CURRENT, &c);
    }
}

static void release_current(void)
{
    if (!cur_rc) return;
    wb_egl_current c = { NULL, NULL };
    egl(WB_EGL_MAKE_CURRENT, &c);
    gl_context *gc = get_rc(cur_rc);
    if (gc) gc->owner_tid = 0;
    gl_window *gw = find_window(cur_hwnd);
    if (gw && gw->users) gw->users--;
    cur_rc = 0;
    cur_hdc = 0;
    cur_hwnd = 0;
}

static int make_current(wb_wgl_current *p)
{
    if (!p->rc) { release_current(); return 0; }
    gl_context *gc = get_rc(p->rc);
    if (!gc) { p->error = ERROR_INVALID_HANDLE; return -1; }
    if (gc->owner_tid && gc->owner_tid != cur_tid()) { p->error = ERROR_BUSY; return -1; }
    gl_window *gw = find_window((uint32_t)p->hwnd);
    if (!gw) { p->error = ERROR_INVALID_PIXEL_FORMAT; return -1; }
    int recreated;
    if (ensure_surface(gw, &recreated) < 0) { p->error = ERROR_INVALID_HANDLE; return -1; }
    wb_egl_current c = { gc->ctx, gw->surf };
    if (egl(WB_EGL_MAKE_CURRENT, &c) < 0) { p->error = ERROR_INVALID_OPERATION; return -1; }
    if (cur_rc && cur_rc != p->rc) {
        gl_context *old = get_rc(cur_rc);
        if (old) old->owner_tid = 0;
    }
    gl_window *oldw = cur_rc ? find_window(cur_hwnd) : NULL;
    if (oldw && oldw->users) oldw->users--;
    gw->users++;
    gc->owner_tid = cur_tid();
    cur_rc = p->rc;
    cur_hdc = p->hdc;
    cur_hwnd = (uint32_t)p->hwnd;
    return 0;
}

static int create_context(wb_wgl_context *p, void *share_ctx)
{
    int slot = -1;
    for (int i = 0; i < MAX_GL_CONTEXTS; i++) if (!gl_contexts[i].ctx) { slot = i; break; }
    if (slot < 0) { p->error = ERROR_INVALID_OPERATION; return -1; }
    wb_egl_context c = { NULL, share_ctx, p->major, p->minor, p->profile, p->flags };
    if (egl(WB_EGL_CREATE_CONTEXT, &c) < 0) {
        p->error = p->major ? ERROR_INVALID_VERSION_ARB : ERROR_INVALID_OPERATION;
        return -1;
    }
    gl_contexts[slot] = (gl_context){ c.ctx, 0, p->major, p->minor, p->profile, p->flags };
    p->rc = (uint32_t)slot + 1;
    return 0;
}

/* pbuffer: read the frame back into the top-level's pixels; returns the thread to flush */
static uint32_t readback(gl_window *gw)
{
    int w = gw->w, h = gw->h;
    uint32_t *tmp = malloc((size_t)w * h * 4);
    if (!tmp) return 0;
    wb_egl_readback r = { tmp, w, w, h };
    uint32_t tid = 0;
    if (egl(WB_EGL_READBACK, &r) == 0) {
        pthread_mutex_lock(&win_lock);
        wwin *win = get_win(gw->hwnd), *top = win ? top_of(win) : NULL;
        wb_surface *s = top ? top->surf : NULL;
        if (s && s->bits) {
            int ox, oy;
            origin_in_top(win, &ox, &oy);
            wb_rect dst = { ox, oy, ox + w, oy + h }, full = { 0, 0, s->width, s->height }, d;
            if (rect_intersect(&d, &dst, &full)) {
                for (int y = d.top; y < d.bottom; y++)
                    memcpy(s->bits + (size_t)y * s->stride + d.left, tmp + (size_t)(y - oy) * w + (d.left - ox),
                           (size_t)(d.right - d.left) * 4);
                if (rect_empty(&s->dirty)) s->dirty = d; else rect_union(&s->dirty, &d);
                tid = top->tid;
            }
        }
        pthread_mutex_unlock(&win_lock);
    }
    free(tmp);
    return tid;
}

static int swap(wb_wgl_current *p)
{
    uint32_t hwnd = (uint32_t)p->hwnd;
    gl_window *gw = find_window(hwnd);
    if (!gw) { p->error = ERROR_INVALID_PIXEL_FORMAT; return -1; }
    if (!cur_rc || cur_hwnd != hwnd || !gw->surf) return 0;   /* nothing rendered here */
    uint32_t tid = 0;
    uint64_t t0 = fps_now_us();
    if (gw->kind == WB_GLSURF_SUBSURFACE) {
        static int vsync = -1;                   /* Mesa waits for frame callbacks with no timeout: opt-in */
        if (vsync < 0) { const char *v = getenv("WB_GL_VSYNC"); vsync = v && *v == '1'; }
        wb_egl_swap sw = { gw->surf, gw->pw, gw->ph, vsync ? gw->interval : 0 };
        egl(WB_EGL_SWAP, &sw);
        __atomic_store_n(&gw->waiting_ms, 0, __ATOMIC_RELEASE);
        pthread_mutex_lock(&win_lock);
        wwin *t = get_win(gw->top);
        tid = t ? t->tid : 0;                    /* a top-level present held back for this frame goes now */
        pthread_mutex_unlock(&win_lock);
    } else if (gw->kind == WB_GLSURF_PBUFFER) {
        tid = readback(gw);
    }
    fps_note((1ULL << 60) | hwnd, gw->pw, gw->ph, fps_now_us() - t0);
    sync_current();                              /* a resize that came during the frame: the next one is right */
    if (tid) flush_thread(tid);
    return 0;
}

static int wgl_call(uint32_t op, void *params)
{
    int r = 0;
    pthread_mutex_lock(&gl_lock);
    switch (op) {
    case WB_WGL_SET_FORMAT: {
        wb_wgl_format *f = params;
        placement pl = place_of((uint32_t)f->hwnd);
        if (!pl.ok) { r = -1; break; }
        gl_window *gw = find_window((uint32_t)f->hwnd);
        if (gw) { r = gw->format == f->format ? 0 : -1; break; }   /* set once */
        for (int i = 0; i < MAX_GL_WINDOWS && !gw; i++) if (!gl_windows[i].hwnd) gw = &gl_windows[i];
        if (!gw) { r = -1; break; }
        memset(gw, 0, sizeof *gw);
        gw->format = f->format;
        gw->alpha = f->alpha;
        gw->depth = f->depth;
        gw->stencil = f->stencil;
        gw->samples = f->samples;
        gw->top = pl.top;
        __atomic_store_n(&gw->hwnd, (uint32_t)f->hwnd, __ATOMIC_RELEASE);
        __atomic_store_n(&gl_used, 1, __ATOMIC_RELEASE);
        break;
    }
    case WB_WGL_GET_FORMAT: {
        wb_wgl_format *f = params;
        gl_window *gw = find_window((uint32_t)f->hwnd);
        f->format = gw ? gw->format : 0;
        break;
    }
    case WB_WGL_CREATE_CONTEXT: {
        wb_wgl_context *c = params;
        gl_context *share = c->share ? get_rc(c->share) : NULL;
        if (c->share && !share) { c->error = ERROR_INVALID_OPERATION; r = -1; break; }
        r = create_context(c, share ? share->ctx : NULL);
        break;
    }
    case WB_WGL_DELETE_CONTEXT: {
        wb_wgl_context *c = params;
        gl_context *gc = get_rc(c->rc);
        if (!gc) { c->error = ERROR_INVALID_HANDLE; r = -1; break; }
        if (gc->owner_tid && gc->owner_tid != cur_tid()) { c->error = ERROR_BUSY; r = -1; break; }
        if (cur_rc == c->rc) release_current();
        wb_egl_context e = { gc->ctx, NULL, 0, 0, 0, 0 };
        egl(WB_EGL_DESTROY_CONTEXT, &e);
        memset(gc, 0, sizeof *gc);
        break;
    }
    case WB_WGL_MAKE_CURRENT:
        r = make_current(params);
        break;
    case WB_WGL_GET_CURRENT: {
        wb_wgl_current *c = params;
        c->rc = cur_rc;
        c->hdc = cur_hdc;
        c->hwnd = cur_hwnd;
        break;
    }
    case WB_WGL_SWAP:
        r = swap(params);
        break;
    case WB_WGL_SWAP_INTERVAL: {
        wb_wgl_current *c = params;
        gl_window *gw = cur_rc ? find_window(cur_hwnd) : NULL;
        if (!gw) { c->error = ERROR_INVALID_OPERATION; r = -1; break; }
        gw->interval = (int)c->rc;
        break;
    }
    case WB_WGL_SHARE: {
        /* rc starts sharing share's objects: it must not have any yet, so it is
         * recreated in share's group (as drivers that can't merge groups do) */
        wb_wgl_context *c = params;
        gl_context *src = get_rc(c->share), *dst = get_rc(c->rc);
        if (!src || !dst) { c->error = ERROR_INVALID_HANDLE; r = -1; break; }
        if (dst->owner_tid) { c->error = ERROR_BUSY; r = -1; break; }
        wb_egl_context e = { NULL, src->ctx, dst->major, dst->minor, dst->profile, dst->flags };
        if (egl(WB_EGL_CREATE_CONTEXT, &e) < 0) { c->error = ERROR_INVALID_OPERATION; r = -1; break; }
        wb_egl_context old = { dst->ctx, NULL, 0, 0, 0, 0 };
        egl(WB_EGL_DESTROY_CONTEXT, &old);
        dst->ctx = e.ctx;
        break;
    }
    case WB_WGL_PROC:
        r = egl(WB_EGL_PROC, params);
        break;
    default:
        r = -1;
    }
    pthread_mutex_unlock(&gl_lock);
    return r;
}

/* ---------------- hooks from the window manager ---------------- */

/* a window moved or changed size (call without win_lock): every GL window may
 * have a new size or place in its top-level; the caller's own is fixed now */
void gl_window_moved(uint32_t hwnd)
{
    (void)hwnd;
    vk_windows_moved();
    if (!__atomic_load_n(&gl_used, __ATOMIC_ACQUIRE)) return;
    for (int i = 0; i < MAX_GL_WINDOWS; i++)
        if (__atomic_load_n(&gl_windows[i].hwnd, __ATOMIC_ACQUIRE)) __atomic_store_n(&gl_windows[i].stale, 1, __ATOMIC_RELAXED);
    if (!cur_rc) return;
    pthread_mutex_lock(&gl_lock);
    sync_current();
    pthread_mutex_unlock(&gl_lock);
}

/* GetMessage/PeekMessage: the thread's current GL window catches up (call without win_lock) */
void gl_thread_sync(void)
{
    if (!cur_rc) return;
    gl_window *gw = NULL;
    for (int i = 0; i < MAX_GL_WINDOWS && !gw; i++)
        if (__atomic_load_n(&gl_windows[i].hwnd, __ATOMIC_ACQUIRE) == cur_hwnd) gw = &gl_windows[i];
    if (!gw || !__atomic_load_n(&gw->stale, __ATOMIC_RELAXED)) return;
    pthread_mutex_lock(&gl_lock);
    sync_current();
    pthread_mutex_unlock(&gl_lock);
}

/* win_lock held: a GL subsurface of this top-level was resized and has not
 * swapped its frame at the new size yet (for at most GL_WAIT_MS) */
int gl_waiting(uint32_t top)
{
    if (!__atomic_load_n(&gl_used, __ATOMIC_ACQUIRE)) return 0;
    int64_t now = 0;
    for (int i = 0; i < MAX_GL_WINDOWS; i++) {
        gl_window *gw = &gl_windows[i];
        if (!__atomic_load_n(&gw->hwnd, __ATOMIC_ACQUIRE) || __atomic_load_n(&gw->top, __ATOMIC_RELAXED) != top) continue;
        int64_t since = __atomic_load_n(&gw->waiting_ms, __ATOMIC_ACQUIRE);
        if (!since) continue;
        if (!now) now = mono_ms();
        if (now - since < GL_WAIT_MS) return 1;
    }
    return 0;
}

/* DestroyWindow: its pixel format and default framebuffer go with it */
void gl_window_destroyed(uint32_t hwnd)
{
    vk_window_destroyed(hwnd);
    if (!__atomic_load_n(&gl_used, __ATOMIC_ACQUIRE)) return;
    pthread_mutex_lock(&gl_lock);
    gl_window *gw = find_window(hwnd);
    if (gw) {
        if (cur_hwnd == hwnd) release_current();
        if (gw->surf && !gw->users) {
            wb_egl_surface s = { gw->surf, 0, 0, 0, 0, 0, 0, NULL, 0, 0, 0, 0, 0, 0 };
            egl(WB_EGL_DESTROY_SURFACE, &s);
        }
        __atomic_store_n(&gw->hwnd, 0, __ATOMIC_RELEASE);
        gw->surf = NULL;
        gw->waiting_ms = 0;
    }
    pthread_mutex_unlock(&gl_lock);
}

NTSTATUS wb_NtWbUnixCall(ULONG Lib, ULONG Func, PVOID Params)
{
    const wb_gui_driver *d;
    switch (Lib) {
    case WB_UNIX_GL:
        d = gui_driver();
        return d && d->unix_call(WB_UNIX_GL, Func, Params) == 0 ? STATUS_SUCCESS : STATUS_NOT_SUPPORTED;
    case WB_UNIX_WGL:
        if (!Params) return STATUS_INVALID_PARAMETER;
        display();                 /* settled before EGL picks its platform */
        if (!gui_driver()) {
            if (Func == WB_WGL_CREATE_CONTEXT) ((wb_wgl_context *)Params)->error = ERROR_INVALID_OPERATION;
            return STATUS_NOT_SUPPORTED;
        }
        return wgl_call(Func, Params) == 0 ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
    case WB_UNIX_VK: {
        static int settled;
        if (!__atomic_load_n(&settled, __ATOMIC_ACQUIRE)) {   /* before the driver picks Wayland or headless */
            display();
            __atomic_store_n(&settled, 1, __ATOMIC_RELEASE);
        }
        d = gui_driver();
        return d && d->unix_call(WB_UNIX_VK, Func, Params) == 0 ? STATUS_SUCCESS : STATUS_NOT_SUPPORTED;
    }
    case WB_UNIX_VKWSI:
        return Params ? vk_wsi_call(Func, Params) : STATUS_INVALID_PARAMETER;
    case WB_UNIX_CRYPTO:
        return wb_crypto_call(Func, Params);
    case WB_UNIX_AUDIO:
        return wb_audio_call(Func, Params);
    case WB_UNIX_SHELL:
        return wb_shell_call(Func, Params);
    case WB_UNIX_DWRITE:
        d = gui_driver();
        return d && d->unix_call(WB_UNIX_DWRITE, Func, Params) == 0 ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
    }
    return STATUS_INVALID_PARAMETER;
}
