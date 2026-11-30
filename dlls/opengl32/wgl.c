/* wgl.c - opengl32.dll's window-system side (phase 7c-5).
 *
 * The GL entry points are generated (gl_thunks.c) and reach the host's EGL
 * through NtWbUnixCall(WB_UNIX_GL). Here: pixel formats, contexts and
 * SwapBuffers, which the host implements per window and per thread
 * (src/wbcore/win_gl.c), plus the WGL extensions every modern GL program
 * asks for (ARB_create_context, ARB_pixel_format, EXT_swap_control).
 *
 * gdi32's ChoosePixelFormat, DescribePixelFormat, SetPixelFormat,
 * GetPixelFormat and SwapBuffers load this DLL and call the wgl* versions,
 * as on Windows.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "wb/minidll.h"
#include "glthunk.h"

typedef HANDLE HGLRC;
typedef intptr_t (*PROC)(void);

IMPORT HWND WindowFromDC(HDC);

#define ERROR_INVALID_HANDLE       6
#define ERROR_INVALID_PARAMETER    87
#define ERROR_INVALID_PIXEL_FORMAT 2000
#define ERROR_INVALID_OPERATION    4317

typedef struct {
    WORD  nSize, nVersion;
    DWORD dwFlags;
    BYTE  iPixelType, cColorBits, cRedBits, cRedShift, cGreenBits, cGreenShift, cBlueBits, cBlueShift,
          cAlphaBits, cAlphaShift, cAccumBits, cAccumRedBits, cAccumGreenBits, cAccumBlueBits, cAccumAlphaBits,
          cDepthBits, cStencilBits, cAuxBuffers, iLayerType, bReserved;
    DWORD dwLayerMask, dwVisibleMask, dwDamageMask;
} PIXELFORMATDESCRIPTOR;
_Static_assert(sizeof(PIXELFORMATDESCRIPTOR) == 40, "PIXELFORMATDESCRIPTOR");

#define PFD_DOUBLEBUFFER          0x00000001
#define PFD_DRAW_TO_WINDOW        0x00000004
#define PFD_SUPPORT_OPENGL        0x00000020
#define PFD_SWAP_EXCHANGE         0x00000200
#define PFD_SUPPORT_COMPOSITION   0x00008000
#define PFD_DOUBLEBUFFER_DONTCARE 0x40000000
#define PFD_DEPTH_DONTCARE        0x20000000

/* the formats: all RGBA8 on a window, hardware accelerated */
static const struct { int dbl, depth, stencil, samples; } formats[] = {
    { 1, 24, 8, 0 },
    { 0, 24, 8, 0 },
    { 1,  0, 0, 0 },
    { 1, 16, 0, 0 },
    { 1, 24, 8, 4 },              /* multisampled: only wglChoosePixelFormatARB picks it */
};
#define NFORMATS ((int)(sizeof formats / sizeof formats[0]))

static int wgl(ULONG op, void *p) { return NT_SUCCESS(NtWbUnixCall(WB_UNIX_WGL, op, p)); }

static BOOL fail(DWORD e) { SetLastError(e); return FALSE; }

/* ---------------- pixel formats ---------------- */

EXPORT int wglDescribePixelFormat(HDC hdc, int index, UINT size, PIXELFORMATDESCRIPTOR *pfd)
{
    (void)hdc;
    if (!pfd) return NFORMATS;
    if (index < 1 || index > NFORMATS || size < sizeof *pfd) return fail(ERROR_INVALID_PARAMETER);
    memset(pfd, 0, sizeof *pfd);
    pfd->nSize = sizeof *pfd;
    pfd->nVersion = 1;
    pfd->dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_SUPPORT_COMPOSITION |
                   (formats[index - 1].dbl ? PFD_DOUBLEBUFFER | PFD_SWAP_EXCHANGE : 0);
    pfd->iPixelType = 0;                             /* PFD_TYPE_RGBA */
    pfd->cColorBits = 32;
    pfd->cRedBits = 8;   pfd->cRedShift = 16;
    pfd->cGreenBits = 8; pfd->cGreenShift = 8;
    pfd->cBlueBits = 8;  pfd->cBlueShift = 0;
    pfd->cAlphaBits = 8; pfd->cAlphaShift = 24;
    pfd->cDepthBits = (BYTE)formats[index - 1].depth;
    pfd->cStencilBits = (BYTE)formats[index - 1].stencil;
    return NFORMATS;
}

EXPORT int wglChoosePixelFormat(HDC hdc, const PIXELFORMATDESCRIPTOR *pfd)
{
    (void)hdc;
    if (!pfd || pfd->nSize != sizeof *pfd) return fail(ERROR_INVALID_PARAMETER);
    int best = 0, best_score = 0x7FFFFFFF;
    for (int i = 0; i < NFORMATS; i++) {
        if (formats[i].samples) continue;
        int score = 0;
        if (!(pfd->dwFlags & PFD_DOUBLEBUFFER_DONTCARE) && !!(pfd->dwFlags & PFD_DOUBLEBUFFER) != formats[i].dbl)
            score += 1000;
        if (!(pfd->dwFlags & PFD_DEPTH_DONTCARE)) {
            if (pfd->cDepthBits && !formats[i].depth) score += 500;
            else if (pfd->cDepthBits > formats[i].depth) score += 100;
            else score += (formats[i].depth - pfd->cDepthBits) / 8;
        }
        if (pfd->cStencilBits > formats[i].stencil) score += 300;
        if (score < best_score) { best_score = score; best = i + 1; }
    }
    return best;
}

EXPORT BOOL wglSetPixelFormat(HDC hdc, int format, const PIXELFORMATDESCRIPTOR *pfd)
{
    (void)pfd;
    if (format < 1 || format > NFORMATS) return fail(ERROR_INVALID_PIXEL_FORMAT);
    HWND hwnd = WindowFromDC(hdc);
    if (!hwnd) return fail(ERROR_INVALID_PIXEL_FORMAT);
    wb_wgl_format f = { (uint64_t)(uintptr_t)hwnd, format, 8, formats[format - 1].depth,
                        formats[format - 1].stencil, formats[format - 1].samples };
    return wgl(WB_WGL_SET_FORMAT, &f) ? TRUE : fail(ERROR_INVALID_PIXEL_FORMAT);
}

EXPORT int wglGetPixelFormat(HDC hdc)
{
    HWND hwnd = WindowFromDC(hdc);
    if (!hwnd) return fail(ERROR_INVALID_PIXEL_FORMAT);
    wb_wgl_format f = { (uint64_t)(uintptr_t)hwnd, 0, 0, 0, 0, 0 };
    if (!wgl(WB_WGL_GET_FORMAT, &f) || !f.format) return fail(ERROR_INVALID_PIXEL_FORMAT);
    return f.format;
}

/* ---------------- contexts ---------------- */

static HGLRC create_context(HDC hdc, HGLRC share, int major, int minor, int profile, int flags)
{
    if (!wglGetPixelFormat(hdc)) return NULL;       /* error set */
    wb_wgl_context c = { 0, (uint32_t)(uintptr_t)share, major, minor, profile, flags, 0 };
    if (!wgl(WB_WGL_CREATE_CONTEXT, &c)) { SetLastError(c.error ? (DWORD)c.error : ERROR_INVALID_OPERATION); return NULL; }
    return (HGLRC)(uintptr_t)c.rc;
}

EXPORT HGLRC wglCreateContext(HDC hdc) { return create_context(hdc, NULL, 0, 0, 0, 0); }

EXPORT HGLRC wglCreateLayerContext(HDC hdc, int layer)
{
    if (layer) { SetLastError(ERROR_INVALID_PARAMETER); return NULL; }
    return wglCreateContext(hdc);
}

EXPORT BOOL wglDeleteContext(HGLRC rc)
{
    wb_wgl_context c = { (uint32_t)(uintptr_t)rc, 0, 0, 0, 0, 0, 0 };
    if (!wgl(WB_WGL_DELETE_CONTEXT, &c)) return fail(c.error ? (DWORD)c.error : ERROR_INVALID_HANDLE);
    return TRUE;
}

EXPORT BOOL wglMakeCurrent(HDC hdc, HGLRC rc)
{
    wb_wgl_current c = { (uint64_t)(uintptr_t)hdc, 0, (uint32_t)(uintptr_t)rc, 0 };
    if (rc) {
        HWND hwnd = WindowFromDC(hdc);
        if (!hwnd) return fail(ERROR_INVALID_HANDLE);
        c.hwnd = (uint64_t)(uintptr_t)hwnd;
    }
    if (!wgl(WB_WGL_MAKE_CURRENT, &c)) return fail(c.error ? (DWORD)c.error : ERROR_INVALID_HANDLE);
    return TRUE;
}

EXPORT HGLRC wglGetCurrentContext(void)
{
    wb_wgl_current c = { 0, 0, 0, 0 };
    wgl(WB_WGL_GET_CURRENT, &c);
    return (HGLRC)(uintptr_t)c.rc;
}

EXPORT HDC wglGetCurrentDC(void)
{
    wb_wgl_current c = { 0, 0, 0, 0 };
    wgl(WB_WGL_GET_CURRENT, &c);
    return c.rc ? (HDC)(uintptr_t)c.hdc : NULL;
}

EXPORT BOOL wglShareLists(HGLRC src, HGLRC dst)
{
    wb_wgl_context c = { (uint32_t)(uintptr_t)dst, (uint32_t)(uintptr_t)src, 0, 0, 0, 0, 0 };
    if (!wgl(WB_WGL_SHARE, &c)) return fail(c.error ? (DWORD)c.error : ERROR_INVALID_OPERATION);
    return TRUE;
}

EXPORT BOOL wglCopyContext(HGLRC src, HGLRC dst, UINT mask)
{
    (void)src; (void)dst; (void)mask;
    return fail(ERROR_INVALID_OPERATION);
}

EXPORT BOOL wglSwapBuffers(HDC hdc)
{
    HWND hwnd = WindowFromDC(hdc);
    if (!hwnd) return fail(ERROR_INVALID_HANDLE);
    wb_wgl_current c = { (uint64_t)(uintptr_t)hdc, (uint64_t)(uintptr_t)hwnd, 0, 0 };
    if (!wgl(WB_WGL_SWAP, &c)) return fail(c.error ? (DWORD)c.error : ERROR_INVALID_PIXEL_FORMAT);
    return TRUE;
}

EXPORT BOOL wglSwapLayerBuffers(HDC hdc, UINT planes)
{
    return planes & 1 ? wglSwapBuffers(hdc) : TRUE;   /* WGL_SWAP_MAIN_PLANE */
}

/* overlay planes and font display lists: not supported */
EXPORT BOOL wglDescribeLayerPlane(HDC hdc, int format, int plane, UINT size, void *lpd)
{
    (void)hdc; (void)format; (void)plane; (void)size; (void)lpd;
    return FALSE;
}
EXPORT int wglGetLayerPaletteEntries(HDC hdc, int plane, int start, int n, DWORD *colors)
{
    (void)hdc; (void)plane; (void)start; (void)n; (void)colors;
    return 0;
}
EXPORT int wglSetLayerPaletteEntries(HDC hdc, int plane, int start, int n, const DWORD *colors)
{
    (void)hdc; (void)plane; (void)start; (void)n; (void)colors;
    return 0;
}
EXPORT BOOL wglRealizeLayerPalette(HDC hdc, int plane, BOOL realize)
{
    (void)hdc; (void)plane; (void)realize;
    return FALSE;
}
EXPORT BOOL wglUseFontBitmapsA(HDC hdc, DWORD first, DWORD count, DWORD base)
{
    (void)hdc; (void)first; (void)count; (void)base;
    return fail(ERROR_INVALID_OPERATION);
}
EXPORT BOOL wglUseFontBitmapsW(HDC hdc, DWORD first, DWORD count, DWORD base)
{
    return wglUseFontBitmapsA(hdc, first, count, base);
}
EXPORT BOOL wglUseFontOutlinesA(HDC hdc, DWORD first, DWORD count, DWORD base, float dev, float ext, int fmt, void *gmf)
{
    (void)hdc; (void)first; (void)count; (void)base; (void)dev; (void)ext; (void)fmt; (void)gmf;
    return fail(ERROR_INVALID_OPERATION);
}
EXPORT BOOL wglUseFontOutlinesW(HDC hdc, DWORD first, DWORD count, DWORD base, float dev, float ext, int fmt, void *gmf)
{
    return wglUseFontOutlinesA(hdc, first, count, base, dev, ext, fmt, gmf);
}

/* ---------------- WGL extensions ---------------- */

static const char wgl_extensions[] =
    "WGL_ARB_extensions_string WGL_EXT_extensions_string WGL_ARB_create_context "
    "WGL_ARB_create_context_profile WGL_ARB_pixel_format WGL_ARB_multisample WGL_EXT_swap_control";

static const char *wglGetExtensionsStringARB(HDC hdc) { (void)hdc; return wgl_extensions; }
static const char *wglGetExtensionsStringEXT(void) { return wgl_extensions; }

#define WGL_CONTEXT_MAJOR_VERSION_ARB  0x2091
#define WGL_CONTEXT_MINOR_VERSION_ARB  0x2092
#define WGL_CONTEXT_LAYER_PLANE_ARB    0x2093
#define WGL_CONTEXT_FLAGS_ARB          0x2094
#define WGL_CONTEXT_PROFILE_MASK_ARB   0x9126
#define ERROR_INVALID_VERSION_ARB      0x2095
#define ERROR_INVALID_PROFILE_ARB      0x2096

static HGLRC wglCreateContextAttribsARB(HDC hdc, HGLRC share, const int *attrs)
{
    int major = 1, minor = 0, profile = 0, flags = 0, profile_set = 0;
    for (const int *a = attrs; a && a[0]; a += 2) {
        switch (a[0]) {
        case WGL_CONTEXT_MAJOR_VERSION_ARB: major = a[1]; break;
        case WGL_CONTEXT_MINOR_VERSION_ARB: minor = a[1]; break;
        case WGL_CONTEXT_FLAGS_ARB:         flags = a[1]; break;
        case WGL_CONTEXT_PROFILE_MASK_ARB:  profile = a[1]; profile_set = 1; break;
        case WGL_CONTEXT_LAYER_PLANE_ARB:
            if (a[1]) { SetLastError(ERROR_INVALID_PARAMETER); return NULL; }
            break;
        default: break;                              /* robustness, no_error...: accepted, ignored */
        }
    }
    if (major < 1 || (major == 1 && minor > 5) || (major == 2 && minor > 1) || (major == 3 && minor > 3) ||
        (major == 4 && minor > 6) || major > 4 || minor < 0) {
        SetLastError(ERROR_INVALID_VERSION_ARB);
        return NULL;
    }
    if (major * 10 + minor >= 32) {
        if (!profile_set) profile = 1;               /* core by default */
        if (profile != 1 && profile != 2) { SetLastError(ERROR_INVALID_PROFILE_ARB); return NULL; }
    } else {
        profile = 0;
    }
    if (major == 1 && minor == 0) major = 0;         /* no version asked: whatever the driver gives */
    return create_context(hdc, share, major, minor, profile, flags & 3);
}

#define WGL_NUMBER_PIXEL_FORMATS_ARB  0x2000
#define WGL_DRAW_TO_WINDOW_ARB        0x2001
#define WGL_DRAW_TO_BITMAP_ARB        0x2002
#define WGL_ACCELERATION_ARB          0x2003
#define WGL_NEED_PALETTE_ARB          0x2004
#define WGL_NEED_SYSTEM_PALETTE_ARB   0x2005
#define WGL_SWAP_LAYER_BUFFERS_ARB    0x2006
#define WGL_SWAP_METHOD_ARB           0x2007
#define WGL_NUMBER_OVERLAYS_ARB       0x2008
#define WGL_NUMBER_UNDERLAYS_ARB      0x2009
#define WGL_TRANSPARENT_ARB           0x200A
#define WGL_SHARE_DEPTH_ARB           0x200C
#define WGL_SHARE_STENCIL_ARB         0x200D
#define WGL_SHARE_ACCUM_ARB           0x200E
#define WGL_SUPPORT_GDI_ARB           0x200F
#define WGL_SUPPORT_OPENGL_ARB        0x2010
#define WGL_DOUBLE_BUFFER_ARB         0x2011
#define WGL_STEREO_ARB                0x2012
#define WGL_PIXEL_TYPE_ARB            0x2013
#define WGL_COLOR_BITS_ARB            0x2014
#define WGL_RED_BITS_ARB              0x2015
#define WGL_RED_SHIFT_ARB             0x2016
#define WGL_GREEN_BITS_ARB            0x2017
#define WGL_GREEN_SHIFT_ARB           0x2018
#define WGL_BLUE_BITS_ARB             0x2019
#define WGL_BLUE_SHIFT_ARB            0x201A
#define WGL_ALPHA_BITS_ARB            0x201B
#define WGL_ALPHA_SHIFT_ARB           0x201C
#define WGL_ACCUM_BITS_ARB            0x201D
#define WGL_ACCUM_ALPHA_BITS_ARB      0x2021
#define WGL_DEPTH_BITS_ARB            0x2022
#define WGL_STENCIL_BITS_ARB          0x2023
#define WGL_AUX_BUFFERS_ARB           0x2024
#define WGL_FULL_ACCELERATION_ARB     0x2027
#define WGL_SWAP_EXCHANGE_ARB         0x2028
#define WGL_TYPE_RGBA_ARB             0x202B
#define WGL_SAMPLE_BUFFERS_ARB        0x2041
#define WGL_SAMPLES_ARB               0x2042

/* one attribute of a format; 0 = unknown attribute */
static int format_attr(int index, int attr, int *value)
{
    if (attr == WGL_NUMBER_PIXEL_FORMATS_ARB) { *value = NFORMATS; return 1; }
    if (index < 1 || index > NFORMATS) return 0;
    int i = index - 1;
    switch (attr) {
    case WGL_DRAW_TO_WINDOW_ARB: case WGL_SUPPORT_OPENGL_ARB: *value = 1; break;
    case WGL_ACCELERATION_ARB:   *value = WGL_FULL_ACCELERATION_ARB; break;
    case WGL_SWAP_METHOD_ARB:    *value = WGL_SWAP_EXCHANGE_ARB; break;
    case WGL_PIXEL_TYPE_ARB:     *value = WGL_TYPE_RGBA_ARB; break;
    case WGL_DOUBLE_BUFFER_ARB:  *value = formats[i].dbl; break;
    case WGL_COLOR_BITS_ARB:     *value = 32; break;
    case WGL_RED_BITS_ARB: case WGL_GREEN_BITS_ARB: case WGL_BLUE_BITS_ARB: case WGL_ALPHA_BITS_ARB: *value = 8; break;
    case WGL_RED_SHIFT_ARB:      *value = 16; break;
    case WGL_GREEN_SHIFT_ARB:    *value = 8; break;
    case WGL_BLUE_SHIFT_ARB:     *value = 0; break;
    case WGL_ALPHA_SHIFT_ARB:    *value = 24; break;
    case WGL_DEPTH_BITS_ARB:     *value = formats[i].depth; break;
    case WGL_STENCIL_BITS_ARB:   *value = formats[i].stencil; break;
    case WGL_SAMPLE_BUFFERS_ARB: *value = formats[i].samples > 0; break;
    case WGL_SAMPLES_ARB:        *value = formats[i].samples; break;
    default:
        if (attr >= WGL_DRAW_TO_BITMAP_ARB && attr <= WGL_AUX_BUFFERS_ARB) { *value = 0; break; }
        return 0;
    }
    return 1;
}

static BOOL wglGetPixelFormatAttribivARB(HDC hdc, int index, int layer, UINT n, const int *attrs, int *values)
{
    (void)hdc;
    if (layer || !attrs || !values) return fail(ERROR_INVALID_PARAMETER);
    for (UINT k = 0; k < n; k++)
        if (!format_attr(index, attrs[k], &values[k])) return fail(ERROR_INVALID_PARAMETER);
    return TRUE;
}

static BOOL wglGetPixelFormatAttribfvARB(HDC hdc, int index, int layer, UINT n, const int *attrs, float *values)
{
    (void)hdc;
    if (layer || !attrs || !values) return fail(ERROR_INVALID_PARAMETER);
    for (UINT k = 0; k < n; k++) {
        int v;
        if (!format_attr(index, attrs[k], &v)) return fail(ERROR_INVALID_PARAMETER);
        values[k] = (float)v;
    }
    return TRUE;
}

/* exact-match attributes must be equal, the rest are minimums; results go
 * best first (fewest extra depth/stencil/samples bits) */
static BOOL wglChoosePixelFormatARB(HDC hdc, const int *iattrs, const float *fattrs, UINT max, int *out, UINT *count)
{
    (void)hdc;
    if (!count || (max && !out)) return fail(ERROR_INVALID_PARAMETER);
    int ok[NFORMATS], score[NFORMATS];
    for (int i = 0; i < NFORMATS; i++) { ok[i] = 1; score[i] = 0; }
    for (int pass = 0; pass < 2; pass++) {
        const int *ia = pass ? NULL : iattrs;
        const float *fa = pass ? fattrs : NULL;
        for (;;) {
            int attr, want;
            if (ia) { if (!ia[0]) break; attr = ia[0]; want = ia[1]; ia += 2; }
            else if (fa) { if (!fa[0]) break; attr = (int)fa[0]; want = (int)fa[1]; fa += 2; }
            else break;
            for (int i = 0; i < NFORMATS; i++) {
                int v;
                if (!format_attr(i + 1, attr, &v)) return fail(ERROR_INVALID_PARAMETER);
                switch (attr) {
                case WGL_COLOR_BITS_ARB: case WGL_RED_BITS_ARB: case WGL_GREEN_BITS_ARB: case WGL_BLUE_BITS_ARB:
                case WGL_ALPHA_BITS_ARB: case WGL_DEPTH_BITS_ARB: case WGL_STENCIL_BITS_ARB: case WGL_SAMPLES_ARB:
                case WGL_ACCUM_BITS_ARB: case WGL_AUX_BUFFERS_ARB:
                    if (v < want) ok[i] = 0;
                    break;
                case WGL_SWAP_METHOD_ARB:             /* exchange can do what copy/undefined promise */
                case WGL_NUMBER_OVERLAYS_ARB: case WGL_NUMBER_UNDERLAYS_ARB:
                    break;
                default:
                    if (v != want) ok[i] = 0;
                }
            }
        }
    }
    for (int i = 0; i < NFORMATS; i++)
        score[i] = formats[i].samples * 4 + formats[i].depth / 8 + formats[i].stencil / 8 + (formats[i].dbl ? 0 : 1);
    UINT n = 0;
    for (;;) {
        int best = -1;
        for (int i = 0; i < NFORMATS; i++) if (ok[i] && (best < 0 || score[i] < score[best])) best = i;
        if (best < 0) break;
        if (n < max) out[n] = best + 1;
        n++;
        ok[best] = 0;
    }
    *count = n < max ? n : max;
    return TRUE;
}

static int swap_interval = 1;                   /* per process: no TLS in this DLL */
static BOOL wglSwapIntervalEXT(int interval)
{
    if (interval < 0) return fail(ERROR_INVALID_PARAMETER);
    wb_wgl_current c = { 0, 0, (uint32_t)interval, 0 };
    if (!wgl(WB_WGL_SWAP_INTERVAL, &c)) return fail(c.error ? (DWORD)c.error : ERROR_INVALID_OPERATION);
    swap_interval = interval;
    return TRUE;
}
static int wglGetSwapIntervalEXT(void) { return swap_interval; }

static const wb_gl_proc wgl_procs[] = {
    { "wglChoosePixelFormatARB", (void *)wglChoosePixelFormatARB },
    { "wglCreateContextAttribsARB", (void *)wglCreateContextAttribsARB },
    { "wglGetExtensionsStringARB", (void *)wglGetExtensionsStringARB },
    { "wglGetExtensionsStringEXT", (void *)wglGetExtensionsStringEXT },
    { "wglGetPixelFormatAttribfvARB", (void *)wglGetPixelFormatAttribfvARB },
    { "wglGetPixelFormatAttribivARB", (void *)wglGetPixelFormatAttribivARB },
    { "wglGetSwapIntervalEXT", (void *)wglGetSwapIntervalEXT },
    { "wglSwapIntervalEXT", (void *)wglSwapIntervalEXT },
};

static int cstrcmp(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return (unsigned char)*a - (unsigned char)*b;
}

/* NULL without a current context, as on Windows */
EXPORT PROC wglGetProcAddress(const char *name)
{
    if (!name || !wglGetCurrentContext()) return NULL;
    for (unsigned i = 0; i < sizeof wgl_procs / sizeof wgl_procs[0]; i++)
        if (!cstrcmp(name, wgl_procs[i].name)) return (PROC)wgl_procs[i].fn;
    unsigned lo = 0, hi = wb_gl_nprocs;
    while (lo < hi) {
        unsigned mid = (lo + hi) / 2;
        int c = cstrcmp(name, wb_gl_procs[mid].name);
        if (!c) return (PROC)wb_gl_procs[mid].fn;
        if (c < 0) hi = mid; else lo = mid + 1;
    }
    return NULL;
}
