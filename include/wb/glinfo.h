/* glinfo.h - the "unix call" thunk (NtWbUnixCall) and the OpenGL calls
 * that travel through it (phase 7c-5).
 *
 * NtWbUnixCall(lib, func, params) hands a block of parameters to a host
 * library. It is the one generic way PE code reaches native libraries
 * (EGL/GL now, Vulkan in phase 8):
 *
 *   WB_UNIX_GL   opengl32's GL thunks: func = entry point number in
 *                spec/gl.spec, params = 64-bit argument slots, the result in
 *                the slot after the last argument. Straight to the driver.
 *   WB_UNIX_WGL  opengl32's window-system calls: the host (win_gl.c) owns
 *                per-window pixel formats and default framebuffers and uses
 *                WB_UNIX_EGL for the native side.
 *   WB_UNIX_EGL  host -> driver only (winbridge-gui.so, src/gui/egl.c).
 *   WB_UNIX_VK*  Vulkan (phase 8a), see wb/vkinfo.h.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef WB_GLINFO_H
#define WB_GLINFO_H

#include <stdint.h>

enum { WB_UNIX_GL = 1, WB_UNIX_WGL = 2, WB_UNIX_EGL = 3,
       WB_UNIX_VK = 4, WB_UNIX_VKWSI = 5, WB_UNIX_VKDRV = 6 };   /* Vulkan: see wb/vkinfo.h */

/* ---- WB_UNIX_WGL (PE -> host) ---- */
enum {
    WB_WGL_SET_FORMAT = 1,     /* wb_wgl_format: once per window */
    WB_WGL_GET_FORMAT,         /* wb_wgl_format: format out (0: none) */
    WB_WGL_CREATE_CONTEXT,     /* wb_wgl_context */
    WB_WGL_DELETE_CONTEXT,     /* wb_wgl_context: rc */
    WB_WGL_MAKE_CURRENT,       /* wb_wgl_current: rc 0 releases */
    WB_WGL_GET_CURRENT,        /* wb_wgl_current: rc, hdc out */
    WB_WGL_SWAP,               /* wb_wgl_current: hwnd */
    WB_WGL_SHARE,              /* wb_wgl_context: rc shares share's objects */
    WB_WGL_PROC,               /* wb_wgl_proc: does the host have it */
    WB_WGL_SWAP_INTERVAL,      /* wb_wgl_current: rc = the interval, for the current window (7c-6) */
};

typedef struct {
    uint64_t hwnd;
    int32_t  format;           /* 1-based pixel format index */
    int32_t  alpha, depth, stencil, samples;
} wb_wgl_format;

typedef struct {
    uint32_t rc;               /* HGLRC (in/out) */
    uint32_t share;            /* HGLRC to share objects with, 0 none */
    int32_t  major, minor;     /* 0: whatever the driver gives (compatibility) */
    int32_t  profile;          /* WGL_CONTEXT_PROFILE_MASK_ARB bits: 1 core, 2 compatibility */
    int32_t  flags;            /* WGL_CONTEXT_FLAGS_ARB: 1 debug, 2 forward compatible */
    int32_t  error;            /* Win32 error on failure */
} wb_wgl_context;

typedef struct {
    uint64_t hdc, hwnd;
    uint32_t rc;
    int32_t  error;
} wb_wgl_current;

typedef struct {
    const char *name;
    int32_t     found;
} wb_wgl_proc;

/* ---- WB_UNIX_EGL (host -> driver) ---- */
enum {
    WB_EGL_CREATE_CONTEXT = 1, /* wb_egl_context */
    WB_EGL_DESTROY_CONTEXT,    /* wb_egl_context: ctx */
    WB_EGL_CREATE_SURFACE,     /* wb_egl_surface: an offscreen default framebuffer */
    WB_EGL_DESTROY_SURFACE,    /* wb_egl_surface: surf */
    WB_EGL_MAKE_CURRENT,       /* wb_egl_current: ctx NULL releases */
    WB_EGL_READBACK,           /* wb_egl_readback: the current default framebuffer, top-down BGRA */
    WB_EGL_PROC,               /* wb_wgl_proc */
    WB_EGL_PLACE_SURFACE,      /* wb_egl_surface: a subsurface's new size/position (7c-6) */
    WB_EGL_SWAP,               /* wb_egl_swap: present a subsurface (7c-6) */
};

/* default framebuffers (wb_egl_surface.kind) */
enum {
    WB_GLSURF_NONE = 0,        /* no surface could be made: current without one */
    WB_GLSURF_PBUFFER,         /* offscreen; SwapBuffers reads it back into the window's pixels */
    WB_GLSURF_SUBSURFACE,      /* a wl_subsurface of the top-level, presented by EGL itself */
};

typedef struct {
    void    *ctx;              /* out (create) / in */
    void    *share;
    int32_t  major, minor, profile, flags;
} wb_egl_context;

typedef struct {
    void    *surf;             /* out (create) / in */
    int32_t  width, height;
    int32_t  alpha, depth, stencil, samples;
    void    *parent;           /* the top-level's driver surface: try a subsurface; NULL: pbuffer */
    int32_t  x, y;             /* position in the top-level, pixels */
    int32_t  scale120;         /* the top-level's render scale */
    int32_t  parent_w, parent_h;   /* the top-level's size: the subsurface is cropped to it */
    int32_t  kind;             /* out: WB_GLSURF_* */
} wb_egl_surface;

typedef struct {
    void    *surf;
    int32_t  parent_w, parent_h;   /* the top-level's size this frame belongs with */
    int32_t  interval;         /* swap interval */
} wb_egl_swap;

typedef struct {
    void *ctx, *surf;
} wb_egl_current;

typedef struct {
    uint32_t *bits;
    int32_t   stride_px, width, height;
} wb_egl_readback;

#endif
