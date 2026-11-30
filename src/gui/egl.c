/* egl.c - OpenGL for opengl32.dll on EGL (phase 7c-5), part of
 * winbridge-gui.so. Reached through NtWbUnixCall (include/wb/glinfo.h).
 *
 * libEGL is dlopen'ed on the first GL call, so programs that never touch GL
 * never load it. The EGL display is Mesa's surfaceless platform: windows get
 * an offscreen default framebuffer (a pbuffer at the client size) and
 * SwapBuffers reads it back into the window's pixels, which go to the
 * compositor like any other frame. Phase 7c-6 replaces the read-back with
 * wl_subsurfaces.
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

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gl_host.c"

static void *(*p_eglGetProcAddress)(const char *);
static EGLDisplay (*p_eglGetDisplay)(EGLNativeDisplayType);
static EGLDisplay (*p_eglGetPlatformDisplay)(EGLenum, void *, const EGLAttrib *);
static EGLBoolean (*p_eglInitialize)(EGLDisplay, EGLint *, EGLint *);
static const char *(*p_eglQueryString)(EGLDisplay, EGLint);
static EGLBoolean (*p_eglBindAPI)(EGLenum);
static EGLBoolean (*p_eglChooseConfig)(EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *);
static EGLContext (*p_eglCreateContext)(EGLDisplay, EGLConfig, EGLContext, const EGLint *);
static EGLBoolean (*p_eglDestroyContext)(EGLDisplay, EGLContext);
static EGLSurface (*p_eglCreatePbufferSurface)(EGLDisplay, EGLConfig, const EGLint *);
static EGLBoolean (*p_eglDestroySurface)(EGLDisplay, EGLSurface);
static EGLBoolean (*p_eglMakeCurrent)(EGLDisplay, EGLSurface, EGLSurface, EGLContext);
static EGLint (*p_eglGetError)(void);

static EGLDisplay dpy = EGL_NO_DISPLAY;
static int no_config;                  /* EGL_KHR_no_config_context */
static EGLConfig any_config;           /* contexts without no_config_context */
static int egl_state;                  /* 0 untried, 1 ok, -1 failed */
static pthread_once_t egl_once = PTHREAD_ONCE_INIT;

static void *gl_fp[GL_NFUNCS];         /* resolved entry points; (void *)1: missing */

static int has_ext(const char *list, const char *ext)
{
    size_t n = strlen(ext);
    for (const char *p = list; p && (p = strstr(p, ext)); p += n)
        if ((p == list || p[-1] == ' ') && (p[n] == ' ' || !p[n])) return 1;
    return 0;
}

static EGLConfig choose_config(int alpha, int depth, int stencil, int samples, int pbuffer)
{
    EGLint attrs[] = {
        EGL_SURFACE_TYPE, pbuffer ? EGL_PBUFFER_BIT : 0,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, alpha,
        EGL_DEPTH_SIZE, depth, EGL_STENCIL_SIZE, stencil,
        EGL_SAMPLE_BUFFERS, samples > 1, EGL_SAMPLES, samples > 1 ? samples : 0,
        EGL_NONE
    };
    EGLConfig c = NULL;
    EGLint n = 0;
    if (!p_eglChooseConfig(dpy, attrs, &c, 1, &n) || n < 1) return NULL;
    return c;
}

static void egl_load(void)
{
    egl_state = -1;
    void *h = dlopen("libEGL.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!h) { fprintf(stderr, "winbridge: no libEGL.so.1: %s\n", dlerror()); return; }
#define SYM(n) p_##n = (__typeof__(p_##n))dlsym(h, #n)
    SYM(eglGetProcAddress); SYM(eglGetDisplay); SYM(eglInitialize); SYM(eglQueryString); SYM(eglBindAPI);
    SYM(eglChooseConfig); SYM(eglCreateContext); SYM(eglDestroyContext); SYM(eglCreatePbufferSurface);
    SYM(eglDestroySurface); SYM(eglMakeCurrent); SYM(eglGetError); SYM(eglGetPlatformDisplay);
#undef SYM
    if (!p_eglGetProcAddress || !p_eglInitialize || !p_eglCreateContext || !p_eglMakeCurrent) return;
    if (!p_eglGetPlatformDisplay) p_eglGetPlatformDisplay = (__typeof__(p_eglGetPlatformDisplay))p_eglGetProcAddress("eglGetPlatformDisplayEXT");
    const char *client = p_eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS);
    if (p_eglGetPlatformDisplay && has_ext(client, "EGL_MESA_platform_surfaceless"))
        dpy = p_eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
    if (dpy == EGL_NO_DISPLAY && p_eglGetDisplay) dpy = p_eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLint maj = 0, min = 0;
    if (dpy == EGL_NO_DISPLAY || !p_eglInitialize(dpy, &maj, &min)) {
        fprintf(stderr, "winbridge: EGL initialization failed (0x%x)\n", p_eglGetError ? p_eglGetError() : 0);
        return;
    }
    if (!p_eglBindAPI(EGL_OPENGL_API)) { fprintf(stderr, "winbridge: EGL without desktop OpenGL\n"); return; }
    const char *ext = p_eglQueryString(dpy, EGL_EXTENSIONS);
    no_config = has_ext(ext, "EGL_KHR_no_config_context");
    if (!no_config && !(any_config = choose_config(8, 24, 8, 0, 1))) {
        fprintf(stderr, "winbridge: no EGL config for OpenGL\n");
        return;
    }
    if (getenv("WB_DEBUG")) fprintf(stderr, "winbridge: EGL %d.%d (%s)\n", maj, min, p_eglQueryString(dpy, EGL_VENDOR));
    egl_state = 1;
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
        EGLConfig cfg = no_config ? choose_config(s->alpha, s->depth, s->stencil, s->samples, 1) : any_config;
        if (!cfg && no_config) cfg = choose_config(0, s->depth, s->stencil, 0, 1);
        if (!cfg) return -1;
        EGLint attrs[] = { EGL_WIDTH, s->width > 0 ? s->width : 1, EGL_HEIGHT, s->height > 0 ? s->height : 1, EGL_NONE };
        s->surf = p_eglCreatePbufferSurface(dpy, cfg, attrs);
        if (s->surf == EGL_NO_SURFACE) { s->surf = NULL; return -1; }
        return 0;
    }
    case WB_EGL_DESTROY_SURFACE:
        p_eglDestroySurface(dpy, ((wb_egl_surface *)params)->surf);
        return 0;
    case WB_EGL_MAKE_CURRENT: {
        wb_egl_current *c = params;
        if (!c->ctx) return p_eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT) ? 0 : -1;
        EGLSurface s = c->surf ? c->surf : EGL_NO_SURFACE;
        return p_eglMakeCurrent(dpy, s, s, c->ctx) ? 0 : -1;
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

int wb_gui_unix_call(uint32_t lib, uint32_t func, void *params)
{
    switch (lib) {
    case WB_UNIX_GL:  return gl_call(func, params);
    case WB_UNIX_EGL: return egl_call(func, params);
    }
    return -1;
}
