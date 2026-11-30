/* win_gl.c - NtWbUnixCall and the window-system half of OpenGL (phase 7c-5)
 *
 * opengl32.dll's GL entry points go straight to the GUI driver
 * (WB_UNIX_GL); its wgl* calls come here (WB_UNIX_WGL). The host owns what
 * WGL ties to windows and threads:
 *
 *   - the pixel format of a window (set once, kept for the window's life)
 *     and its default framebuffer: an EGL pbuffer at the client size,
 *     created on the first wglMakeCurrent and recreated after a resize;
 *   - HGLRC handles (a table of EGL contexts) and each thread's current
 *     context and DC;
 *   - SwapBuffers: the pbuffer is read back into the window's pixels (the
 *     top-level's surface, at the window's place in it) and presented like
 *     any other frame. Phase 7c-6 turns this into a wl_subsurface.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define _GNU_SOURCE
#include "win_private.h"
#include "wb/glinfo.h"

#define ERROR_INVALID_HANDLE        6
#define ERROR_INVALID_PARAMETER     87
#define ERROR_BUSY                  170
#define ERROR_INVALID_PIXEL_FORMAT  2000
#define ERROR_INVALID_OPERATION     4317
#define ERROR_INVALID_VERSION_ARB   0x2095
#define ERROR_INVALID_PROFILE_ARB   0x2096

#define MAX_GL_WINDOWS  256
#define MAX_GL_CONTEXTS 1024

typedef struct {
    uint32_t hwnd;                 /* 0: free */
    int      format, alpha, depth, stencil, samples;
    void    *surf;                 /* EGL pbuffer, NULL until first made current */
    int      w, h;
    int      users;                /* threads with it current */
} gl_window;

typedef struct {
    void    *ctx;                  /* NULL: free slot */
    uint32_t owner_tid;            /* the thread it is current on, 0: none */
    int      major, minor, profile, flags;
} gl_context;

static pthread_mutex_t gl_lock = PTHREAD_MUTEX_INITIALIZER;
static gl_window gl_windows[MAX_GL_WINDOWS];
static gl_context gl_contexts[MAX_GL_CONTEXTS];      /* HGLRC = index + 1 */

static __thread uint32_t cur_rc;
static __thread uint64_t cur_hdc;
static __thread uint32_t cur_hwnd;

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

/* client size of a window, 0 if it is gone */
static int window_size(uint32_t hwnd, int *cw, int *ch)
{
    pthread_mutex_lock(&win_lock);
    wwin *w = get_win(hwnd);
    if (w) { *cw = client_w(w); *ch = client_h(w); }
    pthread_mutex_unlock(&win_lock);
    if (w && *cw < 1) *cw = 1;
    if (w && *ch < 1) *ch = 1;
    return w != NULL;
}

/* the window's default framebuffer at its current size; gl_lock held */
static int ensure_surface(gl_window *gw, int *recreated)
{
    int cw, ch;
    *recreated = 0;
    if (!window_size(gw->hwnd, &cw, &ch)) return -1;
    if (gw->surf && gw->w == cw && gw->h == ch) return 0;
    wb_egl_surface s = { NULL, cw, ch, gw->alpha, gw->depth, gw->stencil, gw->samples };
    if (egl(WB_EGL_CREATE_SURFACE, &s) < 0) return -1;
    if (gw->surf) {
        wb_egl_surface old = { gw->surf, 0, 0, 0, 0, 0, 0 };
        egl(WB_EGL_DESTROY_SURFACE, &old);       /* EGL keeps it alive while current */
    }
    gw->surf = s.surf;
    gw->w = cw;
    gw->h = ch;
    *recreated = 1;
    return 0;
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

/* read the current default framebuffer into the window's pixels and present */
static int swap(wb_wgl_current *p)
{
    uint32_t hwnd = (uint32_t)p->hwnd;
    gl_window *gw = find_window(hwnd);
    if (!gw) { p->error = ERROR_INVALID_PIXEL_FORMAT; return -1; }
    if (!cur_rc || cur_hwnd != hwnd || !gw->surf) return 0;   /* nothing rendered here */
    int w = gw->w, h = gw->h;
    uint32_t *tmp = malloc((size_t)w * h * 4);
    if (!tmp) return -1;
    wb_egl_readback r = { tmp, w, w, h };
    int ok = egl(WB_EGL_READBACK, &r) == 0;
    uint32_t tid = 0;
    if (ok) {
        pthread_mutex_lock(&win_lock);
        wwin *win = get_win(hwnd), *top = win ? top_of(win) : NULL;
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
    /* a resized window gets its new framebuffer for the next frame */
    int recreated;
    if (ensure_surface(gw, &recreated) == 0 && recreated) {
        wb_egl_current c = { get_rc(cur_rc)->ctx, gw->surf };
        egl(WB_EGL_MAKE_CURRENT, &c);
    }
    if (tid) flush_thread(tid);
    return ok ? 0 : -1;
}

static int wgl_call(uint32_t op, void *params)
{
    int r = 0;
    pthread_mutex_lock(&gl_lock);
    switch (op) {
    case WB_WGL_SET_FORMAT: {
        wb_wgl_format *f = params;
        int cw, ch;
        if (!window_size((uint32_t)f->hwnd, &cw, &ch)) { r = -1; break; }
        gl_window *gw = find_window((uint32_t)f->hwnd);
        if (gw) { r = gw->format == f->format ? 0 : -1; break; }   /* set once */
        for (int i = 0; i < MAX_GL_WINDOWS && !gw; i++) if (!gl_windows[i].hwnd) gw = &gl_windows[i];
        if (!gw) { r = -1; break; }
        *gw = (gl_window){ (uint32_t)f->hwnd, f->format, f->alpha, f->depth, f->stencil, f->samples, NULL, 0, 0, 0 };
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

/* DestroyWindow: its pixel format and default framebuffer go with it */
void gl_window_destroyed(uint32_t hwnd)
{
    pthread_mutex_lock(&gl_lock);
    gl_window *gw = find_window(hwnd);
    if (gw) {
        if (cur_hwnd == hwnd) release_current();
        if (gw->surf && !gw->users) {
            wb_egl_surface s = { gw->surf, 0, 0, 0, 0, 0, 0 };
            egl(WB_EGL_DESTROY_SURFACE, &s);
        }
        memset(gw, 0, sizeof *gw);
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
        if (!gui_driver()) {
            if (Func == WB_WGL_CREATE_CONTEXT) ((wb_wgl_context *)Params)->error = ERROR_INVALID_OPERATION;
            return STATUS_NOT_SUPPORTED;
        }
        return wgl_call(Func, Params) == 0 ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
    }
    return STATUS_INVALID_PARAMETER;
}
