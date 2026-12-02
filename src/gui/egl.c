/* egl.c - OpenGL for opengl32.dll on EGL (phases 7c-5, 7c-6), part of
 * winbridge-gui.so. Reached through NtWbUnixCall (include/wb/glinfo.h).
 *
 * libEGL is dlopen'ed when the first GL context is made, so programs that
 * never touch GL never load it. The EGL display depends on the session:
 *
 *   - with a Wayland connection, the Wayland platform on the driver's own
 *     wl_display. A GL window is a wl_subsurface of its top-level (see
 *     wb_wl_sub_* in wayland.c) with a wl_egl_window, presented by
 *     eglSwapBuffers in synchronized mode: the frame shows with the
 *     top-level's next commit, so the top-level and its GL children change
 *     size in the same compositor frame.
 *   - without one (tests, WB_NO_DISPLAY) or with WB_GL_READBACK=1, the
 *     surfaceless platform of Mesa: the default framebuffer is a pbuffer at
 *     the client size and SwapBuffers reads it back into the window pixels.
 *
 * Contexts are created without a config (EGL_KHR_no_config_context), so any
 * context can be made current on any window's surface, as with WGL pixel
 * formats of the same kind. GL entry points are resolved lazily with
 * eglGetProcAddress (EGL_KHR_get_all_proc_addresses covers core functions)
 * and called through the generated wrappers of gl_host.c.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define _GNU_SOURCE
#include "gui.h"
#include "wb/glinfo.h"
#include "wb/dwriteinfo.h"
int wb_dwrite_call(uint32_t func, void *params);   /* dwrite.c */

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <wayland-client.h>
#include <wayland-egl.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gl_host.c"

#ifndef EGL_PRESENT_OPAQUE_EXT
#define EGL_PRESENT_OPAQUE_EXT 0x31DF
#endif

/* wayland.c */
struct wl_display *wb_wl_display(void);
void *wb_wl_sub_create(void *parent, struct wl_surface **out);
void wb_wl_sub_place(void *sub, int x, int y, int w, int h, int pw, int ph, int scale);
void wb_wl_sub_commit_parent(void *sub, int pw, int ph);
void wb_wl_sub_destroy(void *sub);

static void *(*p_eglGetProcAddress)(const char *);
static EGLDisplay (*p_eglGetDisplay)(EGLNativeDisplayType);
static EGLDisplay (*p_eglGetPlatformDisplay)(EGLenum, void *, const EGLAttrib *);
static EGLBoolean (*p_eglInitialize)(EGLDisplay, EGLint *, EGLint *);
static const char *(*p_eglQueryString)(EGLDisplay, EGLint);
static EGLBoolean (*p_eglBindAPI)(EGLenum);
static EGLBoolean (*p_eglChooseConfig)(EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *);
static EGLBoolean (*p_eglGetConfigAttrib)(EGLDisplay, EGLConfig, EGLint, EGLint *);
static EGLContext (*p_eglCreateContext)(EGLDisplay, EGLConfig, EGLContext, const EGLint *);
static EGLBoolean (*p_eglDestroyContext)(EGLDisplay, EGLContext);
static EGLSurface (*p_eglCreatePbufferSurface)(EGLDisplay, EGLConfig, const EGLint *);
static EGLSurface (*p_eglCreateWindowSurface)(EGLDisplay, EGLConfig, EGLNativeWindowType, const EGLint *);
static EGLBoolean (*p_eglDestroySurface)(EGLDisplay, EGLSurface);
static EGLBoolean (*p_eglMakeCurrent)(EGLDisplay, EGLSurface, EGLSurface, EGLContext);
static EGLBoolean (*p_eglSwapBuffers)(EGLDisplay, EGLSurface);
static EGLBoolean (*p_eglSwapInterval)(EGLDisplay, EGLint);
static EGLint (*p_eglGetError)(void);

static EGLDisplay dpy = EGL_NO_DISPLAY;
static int wl_mode;                    /* Wayland platform: GL windows are subsurfaces */
static int no_config;                  /* EGL_KHR_no_config_context */
static int present_opaque;             /* EGL_EXT_present_opaque */
static EGLConfig any_config;           /* contexts without no_config_context */
static int egl_state;                  /* 0 untried, 1 ok, -1 failed */
static pthread_once_t egl_once = PTHREAD_ONCE_INIT;

static void *gl_fp[GL_NFUNCS];         /* resolved entry points; (void *)1: missing */

/* a window's default framebuffer (wb_egl_surface.surf) */
typedef struct {
    EGLSurface egl;                    /* EGL_NO_SURFACE: WB_GLSURF_NONE */
    int        kind;                   /* WB_GLSURF_* */
    struct wl_egl_window *ew;
    void      *sub;                    /* wayland.c glsub */
    int        w, h, interval;
} gsurf;

static int has_ext(const char *list, const char *ext)
{
    size_t n = strlen(ext);
    for (const char *p = list; p && (p = strstr(p, ext)); p += n)
        if ((p == list || p[-1] == ' ') && (p[n] == ' ' || !p[n])) return 1;
    return 0;
}

static EGLConfig choose_config(int alpha, int depth, int stencil, int samples, EGLint surface_type)
{
    EGLint attrs[] = {
        EGL_SURFACE_TYPE, surface_type,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, alpha,
        EGL_DEPTH_SIZE, depth, EGL_STENCIL_SIZE, stencil,
        EGL_SAMPLE_BUFFERS, samples > 1, EGL_SAMPLES, samples > 1 ? samples : 0,
        EGL_NONE
    };
    EGLConfig c[16];
    EGLint n = 0;
    if (!p_eglChooseConfig(dpy, attrs, c, 16, &n) || n < 1) return NULL;
    if (alpha || !p_eglGetConfigAttrib) return c[0];
    /* no alpha asked: prefer a config that really has none (XRGB on Wayland) */
    for (EGLint i = 0; i < n; i++) {
        EGLint a = -1;
        if (p_eglGetConfigAttrib(dpy, c[i], EGL_ALPHA_SIZE, &a) && a == 0) return c[i];
    }
    return c[0];
}

static int egl_init_display(EGLDisplay d, EGLint *maj, EGLint *min)
{
    dpy = d;
    if (dpy == EGL_NO_DISPLAY || !p_eglInitialize(dpy, maj, min)) { dpy = EGL_NO_DISPLAY; return 0; }
    return 1;
}

static void egl_load(void)
{
    int state = -1;
    void *h = dlopen("libEGL.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!h) { fprintf(stderr, "winbridge: no libEGL.so.1: %s\n", dlerror()); goto out; }
#define SYM(n) p_##n = (__typeof__(p_##n))dlsym(h, #n)
    SYM(eglGetProcAddress); SYM(eglGetDisplay); SYM(eglInitialize); SYM(eglQueryString); SYM(eglBindAPI);
    SYM(eglChooseConfig); SYM(eglGetConfigAttrib); SYM(eglCreateContext); SYM(eglDestroyContext);
    SYM(eglCreatePbufferSurface); SYM(eglCreateWindowSurface); SYM(eglDestroySurface); SYM(eglMakeCurrent);
    SYM(eglSwapBuffers); SYM(eglSwapInterval); SYM(eglGetError); SYM(eglGetPlatformDisplay);
#undef SYM
    if (!p_eglGetProcAddress || !p_eglInitialize || !p_eglCreateContext || !p_eglMakeCurrent) goto out;
    if (!p_eglGetPlatformDisplay) p_eglGetPlatformDisplay = (__typeof__(p_eglGetPlatformDisplay))p_eglGetProcAddress("eglGetPlatformDisplayEXT");
    const char *client = p_eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS);
    EGLint maj = 0, min = 0;
    struct wl_display *wd = wb_wl_display();
    const char *rb = getenv("WB_GL_READBACK");
    if (wd && !(rb && *rb == '1') && p_eglGetPlatformDisplay && p_eglCreateWindowSurface && p_eglSwapBuffers &&
        (has_ext(client, "EGL_KHR_platform_wayland") || has_ext(client, "EGL_EXT_platform_wayland")) &&
        egl_init_display(p_eglGetPlatformDisplay(EGL_PLATFORM_WAYLAND_KHR, wd, NULL), &maj, &min))
        wl_mode = 1;
    if (!wl_mode && p_eglGetPlatformDisplay && has_ext(client, "EGL_MESA_platform_surfaceless"))
        egl_init_display(p_eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL), &maj, &min);
    if (dpy == EGL_NO_DISPLAY && p_eglGetDisplay) egl_init_display(p_eglGetDisplay(EGL_DEFAULT_DISPLAY), &maj, &min);
    if (dpy == EGL_NO_DISPLAY) {
        fprintf(stderr, "winbridge: EGL initialization failed (0x%x)\n", p_eglGetError ? p_eglGetError() : 0);
        goto out;
    }
    if (!p_eglBindAPI(EGL_OPENGL_API)) { fprintf(stderr, "winbridge: EGL without desktop OpenGL\n"); goto out; }
    const char *ext = p_eglQueryString(dpy, EGL_EXTENSIONS);
    no_config = has_ext(ext, "EGL_KHR_no_config_context");
    present_opaque = has_ext(ext, "EGL_EXT_present_opaque");
    if (!no_config && !(any_config = choose_config(8, 24, 8, 0, wl_mode ? EGL_WINDOW_BIT : EGL_PBUFFER_BIT))) {
        fprintf(stderr, "winbridge: no EGL config for OpenGL\n");
        goto out;
    }
    if (getenv("WB_DEBUG"))
        fprintf(stderr, "winbridge: EGL %d.%d (%s), %s\n", maj, min, p_eglQueryString(dpy, EGL_VENDOR),
                wl_mode ? "Wayland subsurfaces" : "surfaceless, read-back");
    state = 1;
out:
    __atomic_store_n(&egl_state, state, __ATOMIC_RELEASE);
}

static int egl_ready(void)
{
    pthread_once(&egl_once, egl_load);
    return egl_state > 0;
}

static void *gl_get(const char *name) { return egl_ready() ? p_eglGetProcAddress(name) : NULL; }

/* ---------------- GL entry points ---------------- */

static int gl_call(uint32_t id, uint64_t *s)
{
    if (id >= GL_NFUNCS || !s) return -1;
    /* no context was ever made: nothing to call (EGL starts with the first
     * context, which picks the platform) */
    if (__atomic_load_n(&egl_state, __ATOMIC_ACQUIRE) <= 0) return 0;
    void *fn = __atomic_load_n(&gl_fp[id], __ATOMIC_ACQUIRE);
    if (!fn) {
        fn = gl_get(gl_names[id]);
        if (!fn) fn = (void *)1;
        __atomic_store_n(&gl_fp[id], fn, __ATOMIC_RELEASE);
    }
    if (fn == (void *)1 || gl_wrap_of[id] < 0) return 0;   /* missing, or takes a callback */
    gl_wraps[gl_wrap_of[id]](fn, s);
    return 0;
}

/* ---------------- read-back of the default framebuffer ---------------- */

typedef void (*PGETI)(uint32_t, int32_t *);
typedef void (*PSTOREI)(uint32_t, int32_t);
typedef void (*PBIND)(uint32_t, uint32_t);
typedef void (*PREADBUF)(uint32_t);
typedef void (*PREAD)(int32_t, int32_t, int32_t, int32_t, uint32_t, uint32_t, void *);
typedef void (*PFINISH)(void);

static int readback(const wb_egl_readback *r)
{
    static PGETI getiv;
    static PSTOREI storei;
    static PBIND bind_buffer, bind_fb;
    static PREADBUF read_buffer;
    static PREAD read_pixels;
    static PFINISH finish;
    if (!getiv) {
        storei = (PSTOREI)gl_get("glPixelStorei");
        bind_buffer = (PBIND)gl_get("glBindBuffer");
        bind_fb = (PBIND)gl_get("glBindFramebuffer");
        read_buffer = (PREADBUF)gl_get("glReadBuffer");
        read_pixels = (PREAD)gl_get("glReadPixels");
        finish = (PFINISH)gl_get("glFinish");
        getiv = (PGETI)gl_get("glGetIntegerv");
    }
    if (!getiv || !storei || !bind_buffer || !bind_fb || !read_buffer || !read_pixels || !r->bits || r->width <= 0 || r->height <= 0) return -1;
    enum { PACK_ROW_LENGTH = 0x0D02, PACK_SKIP_ROWS = 0x0D03, PACK_SKIP_PIXELS = 0x0D04, PACK_ALIGNMENT = 0x0D05,
           PIXEL_PACK_BUFFER = 0x88EB, PIXEL_PACK_BUFFER_BINDING = 0x88ED, READ_FRAMEBUFFER = 0x8CA8,
           READ_FRAMEBUFFER_BINDING = 0x8CAA, READ_BUFFER = 0x0C02, BACK = 0x0405, BGRA = 0x80E1, UNSIGNED_BYTE = 0x1401 };
    int32_t row = 0, skip_rows = 0, skip_pixels = 0, align = 4, pbo = 0, fb = 0, rb = BACK;
    getiv(PACK_ROW_LENGTH, &row); getiv(PACK_SKIP_ROWS, &skip_rows); getiv(PACK_SKIP_PIXELS, &skip_pixels);
    getiv(PACK_ALIGNMENT, &align); getiv(PIXEL_PACK_BUFFER_BINDING, &pbo); getiv(READ_FRAMEBUFFER_BINDING, &fb);
    if (fb) bind_fb(READ_FRAMEBUFFER, 0);
    getiv(READ_BUFFER, &rb);
    storei(PACK_ROW_LENGTH, 0); storei(PACK_SKIP_ROWS, 0); storei(PACK_SKIP_PIXELS, 0); storei(PACK_ALIGNMENT, 4);
    if (pbo) bind_buffer(PIXEL_PACK_BUFFER, 0);
    read_buffer(BACK);
    size_t rowb = (size_t)r->width * 4;
    uint8_t *tmp = malloc(rowb * (size_t)r->height);
    if (tmp) {
        if (finish) finish();
        read_pixels(0, 0, r->width, r->height, BGRA, UNSIGNED_BYTE, tmp);
        for (int y = 0; y < r->height; y++)                 /* GL rows go bottom-up */
            memcpy(r->bits + (size_t)y * r->stride_px, tmp + (size_t)(r->height - 1 - y) * rowb, rowb);
        free(tmp);
    }
    read_buffer((uint32_t)rb);
    if (pbo) bind_buffer(PIXEL_PACK_BUFFER, (uint32_t)pbo);
    if (fb) bind_fb(READ_FRAMEBUFFER, (uint32_t)fb);
    storei(PACK_ROW_LENGTH, row); storei(PACK_SKIP_ROWS, skip_rows); storei(PACK_SKIP_PIXELS, skip_pixels); storei(PACK_ALIGNMENT, align);
    return tmp ? 0 : -1;
}

/* ---------------- default framebuffers ---------------- */

static gsurf *create_surface(wb_egl_surface *s)
{
    gsurf *g = calloc(1, sizeof *g);
    if (!g) return NULL;
    g->egl = EGL_NO_SURFACE;
    int w = s->width > 0 ? s->width : 1, h = s->height > 0 ? s->height : 1;
    g->w = w;
    g->h = h;
    g->interval = -1;
    if (wl_mode && s->parent) {
        struct wl_surface *ws = NULL;
        EGLConfig cfg = any_config;
        if (no_config) cfg = choose_config(present_opaque ? s->alpha : 0, s->depth, s->stencil, s->samples, EGL_WINDOW_BIT);
        if (no_config && !cfg) cfg = choose_config(0, s->depth, s->stencil, 0, EGL_WINDOW_BIT);
        if (cfg && (g->sub = wb_wl_sub_create(s->parent, &ws)) && (g->ew = wl_egl_window_create(ws, w, h))) {
            EGLint attrs[] = { EGL_PRESENT_OPAQUE_EXT, EGL_TRUE, EGL_NONE };
            g->egl = p_eglCreateWindowSurface(dpy, cfg, (EGLNativeWindowType)(uintptr_t)g->ew,
                                              present_opaque ? attrs : attrs + 2);
        }
        if (g->egl != EGL_NO_SURFACE) {
            g->kind = WB_GLSURF_SUBSURFACE;
            wb_wl_sub_place(g->sub, s->x, s->y, w, h, s->parent_w, s->parent_h, s->scale120);
            return g;
        }
        if (getenv("WB_DEBUG")) fprintf(stderr, "winbridge: no GL subsurface (0x%x), trying a pbuffer\n", p_eglGetError());
        if (g->ew) wl_egl_window_destroy(g->ew);
        if (g->sub) wb_wl_sub_destroy(g->sub);
        g->ew = NULL;
        g->sub = NULL;
    }
    EGLConfig cfg = no_config ? choose_config(s->alpha, s->depth, s->stencil, s->samples, EGL_PBUFFER_BIT) : any_config;
    if (!cfg && no_config) cfg = choose_config(0, s->depth, s->stencil, 0, EGL_PBUFFER_BIT);
    if (cfg) {
        EGLint attrs[] = { EGL_WIDTH, w, EGL_HEIGHT, h, EGL_NONE };
        g->egl = p_eglCreatePbufferSurface(dpy, cfg, attrs);
    }
    g->kind = g->egl != EGL_NO_SURFACE ? WB_GLSURF_PBUFFER : WB_GLSURF_NONE;   /* NONE: current without a surface */
    return g;
}

static void destroy_surface(gsurf *g)
{
    if (!g) return;
    if (g->egl != EGL_NO_SURFACE) p_eglDestroySurface(dpy, g->egl);
    if (g->ew) wl_egl_window_destroy(g->ew);
    if (g->sub) wb_wl_sub_destroy(g->sub);
    free(g);
}

/* ---------------- EGL calls from the host ---------------- */

static int egl_call(uint32_t op, void *params)
{
    if (!egl_ready()) return -1;
    p_eglBindAPI(EGL_OPENGL_API);                        /* per-thread state */
    switch (op) {
    case WB_EGL_CREATE_CONTEXT: {
        wb_egl_context *c = params;
        EGLint attrs[16], n = 0;
        if (c->major > 0) {
            attrs[n++] = EGL_CONTEXT_MAJOR_VERSION; attrs[n++] = c->major;
            attrs[n++] = EGL_CONTEXT_MINOR_VERSION; attrs[n++] = c->minor;
            if (c->profile) {
                attrs[n++] = EGL_CONTEXT_OPENGL_PROFILE_MASK;
                attrs[n++] = c->profile & 1 ? EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT : EGL_CONTEXT_OPENGL_COMPATIBILITY_PROFILE_BIT;
            }
        }
        if (c->flags & 1) { attrs[n++] = EGL_CONTEXT_OPENGL_DEBUG; attrs[n++] = EGL_TRUE; }
        if (c->flags & 2) { attrs[n++] = EGL_CONTEXT_OPENGL_FORWARD_COMPATIBLE; attrs[n++] = EGL_TRUE; }
        attrs[n] = EGL_NONE;
        c->ctx = p_eglCreateContext(dpy, no_config ? EGL_NO_CONFIG_KHR : any_config, c->share ? c->share : EGL_NO_CONTEXT, attrs);
        if (c->ctx == EGL_NO_CONTEXT) { c->ctx = NULL; return -1; }
        return 0;
    }
    case WB_EGL_DESTROY_CONTEXT:
        p_eglDestroyContext(dpy, ((wb_egl_context *)params)->ctx);
        return 0;
    case WB_EGL_CREATE_SURFACE: {
        wb_egl_surface *s = params;
        gsurf *g = create_surface(s);
        if (!g) return -1;
        s->surf = g;
        s->kind = g->kind;
        return 0;
    }
    case WB_EGL_DESTROY_SURFACE:
        destroy_surface(((wb_egl_surface *)params)->surf);
        return 0;
    case WB_EGL_PLACE_SURFACE: {
        wb_egl_surface *s = params;
        gsurf *g = s->surf;
        if (!g || g->kind != WB_GLSURF_SUBSURFACE) return -1;
        int w = s->width > 0 ? s->width : 1, h = s->height > 0 ? s->height : 1;
        if (w != g->w || h != g->h) wl_egl_window_resize(g->ew, w, h, 0, 0);   /* the next frame has the new size */
        g->w = w;
        g->h = h;
        wb_wl_sub_place(g->sub, s->x, s->y, w, h, s->parent_w, s->parent_h, s->scale120);
        return 0;
    }
    case WB_EGL_MAKE_CURRENT: {
        wb_egl_current *c = params;
        if (!c->ctx) return p_eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT) ? 0 : -1;
        gsurf *g = c->surf;
        EGLSurface s = g ? g->egl : EGL_NO_SURFACE;
        if (!p_eglMakeCurrent(dpy, s, s, c->ctx)) return -1;
        if (g) g->interval = -1;                         /* set again on the next swap */
        return 0;
    }
    case WB_EGL_SWAP: {
        wb_egl_swap *sw = params;
        gsurf *g = sw->surf;
        if (!g || g->kind != WB_GLSURF_SUBSURFACE) return -1;
        if (sw->interval != g->interval && p_eglSwapInterval) {
            p_eglSwapInterval(dpy, sw->interval);
            g->interval = sw->interval;
        }
        if (!p_eglSwapBuffers(dpy, g->egl)) return -1;
        wb_wl_sub_commit_parent(g->sub, sw->parent_w, sw->parent_h);
        return 0;
    }
    case WB_EGL_READBACK:
        return readback(params);
    case WB_EGL_PROC: {
        wb_wgl_proc *p = params;
        p->found = p->name && p_eglGetProcAddress(p->name) != NULL;
        return 0;
    }
    }
    return -1;
}

int wb_vk_unix_call(uint32_t lib, uint32_t func, void *params);

int wb_gui_unix_call(uint32_t lib, uint32_t func, void *params)
{
    switch (lib) {
    case WB_UNIX_GL:  return gl_call(func, params);
    case WB_UNIX_EGL: return egl_call(func, params);
    case WB_UNIX_VK:
    case WB_UNIX_VKDRV: return wb_vk_unix_call(lib, func, params);   /* vulkan.c */
    case WB_UNIX_DWRITE: return wb_dwrite_call(func, params);   /* dwrite.c */
    }
    return -1;
}
