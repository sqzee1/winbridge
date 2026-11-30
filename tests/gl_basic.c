/* gl_basic.c - phase 7c-5: opengl32 over EGL. Pixel formats, contexts,
 * GL calls with integer/float/double/pointer arguments, wglGetProcAddress,
 * WGL_ARB_create_context and SwapBuffers into the window's pixels.
 *
 * Runs without a display (EGL's surfaceless platform). The output was
 * checked against Windows 10/11 with a hardware driver: nothing printed
 * depends on the driver.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "testlib.h"
#include <GL/gl.h>

TESTLIB_CRT

#define GL_MAJOR_VERSION             0x821B
#define GL_CONTEXT_PROFILE_MASK      0x9126
#define GL_CONTEXT_CORE_PROFILE_BIT  0x1
#define WGL_CONTEXT_MAJOR_VERSION_ARB 0x2091
#define WGL_CONTEXT_MINOR_VERSION_ARB 0x2092
#define WGL_CONTEXT_PROFILE_MASK_ARB  0x9126
#define WGL_CONTEXT_CORE_PROFILE_BIT_ARB 0x1
#define WGL_DRAW_TO_WINDOW_ARB  0x2001
#define WGL_SUPPORT_OPENGL_ARB  0x2010
#define WGL_DOUBLE_BUFFER_ARB   0x2011
#define WGL_DEPTH_BITS_ARB      0x2022

typedef HGLRC (WINAPI *PCREATECTX)(HDC, HGLRC, const int *);
typedef const char *(WINAPI *PEXTSTR)(HDC);
typedef BOOL (WINAPI *PCHOOSEARB)(HDC, const int *, const FLOAT *, UINT, int *, UINT *);
typedef void (WINAPI *PGENBUFFERS)(GLsizei, GLuint *);
typedef void (WINAPI *PDELBUFFERS)(GLsizei, const GLuint *);

static int has_word(const char *list, const char *w)
{
    size_t n = t_strlen(w);
    for (const char *p = list; p && *p;) {
        size_t k = 0;
        while (p[k] && p[k] != ' ') k++;
        if (k == n) {
            size_t i = 0;
            while (i < n && p[i] == w[i]) i++;
            if (i == n) return 1;
        }
        p += k;
        while (*p == ' ') p++;
    }
    return 0;
}

static unsigned pixel_at(int x, int y)
{
    GLubyte px[4] = { 0, 0, 0, 0 };
    glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    return (unsigned)px[0] << 24 | (unsigned)px[1] << 16 | (unsigned)px[2] << 8 | px[3];
}

void start(void)
{
    WNDCLASSW wc = { 0 };
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"WbGl";
    wc.style = CS_OWNDC;
    RegisterClassW(&wc);
    HWND hwnd = CreateWindowExW(0, L"WbGl", L"gl", WS_POPUP | WS_VISIBLE, 100, 100, 64, 64, NULL, NULL, wc.hInstance, NULL);
    HDC hdc = GetDC(hwnd);
    MSG m;
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) DispatchMessageW(&m);

    /* ---- pixel formats */
    PIXELFORMATDESCRIPTOR pfd = { 0 };
    pfd.nSize = sizeof pfd;
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
    pfd.cDepthBits = 24;
    pfd.cStencilBits = 8;
    int count = DescribePixelFormat(hdc, 1, 0, NULL);
    t_check(count > 0, "DescribePixelFormat: number of formats", count);
    t_check(GetPixelFormat(hdc) == 0, "GetPixelFormat before SetPixelFormat: 0", GetPixelFormat(hdc));
    int fmt = ChoosePixelFormat(hdc, &pfd);
    t_check(fmt > 0, "ChoosePixelFormat", 0);
    PIXELFORMATDESCRIPTOR got = { 0 };
    DescribePixelFormat(hdc, fmt, sizeof got, &got);
    t_check((got.dwFlags & (PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER)) ==
            (PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER), "chosen format: window, OpenGL, double buffered", got.dwFlags);
    t_check(got.iPixelType == PFD_TYPE_RGBA && got.cRedBits == 8 && got.cGreenBits == 8 && got.cBlueBits == 8,
            "chosen format: RGBA, 8 bits per color", got.cRedBits);
    t_check(got.cDepthBits >= 24 && got.cStencilBits >= 8, "chosen format: depth 24, stencil 8", got.cDepthBits);
    t_check(SetPixelFormat(hdc, fmt, &pfd), "SetPixelFormat", GetLastError());
    t_check(GetPixelFormat(hdc) == fmt, "GetPixelFormat: the format set", GetPixelFormat(hdc));
    t_check(!SetPixelFormat(hdc, fmt == 1 ? 2 : 1, &pfd), "SetPixelFormat again with another format fails", 0);
    t_check(wglGetProcAddress("glGenBuffers") == NULL, "wglGetProcAddress without a context: NULL", 0);

    /* ---- a context */
    HGLRC rc = wglCreateContext(hdc);
    t_check(rc != NULL, "wglCreateContext", GetLastError());
    t_check(wglGetCurrentContext() == NULL, "wglGetCurrentContext before wglMakeCurrent: NULL", 0);
    t_check(wglMakeCurrent(hdc, rc), "wglMakeCurrent", GetLastError());
    t_check(wglGetCurrentContext() == rc && wglGetCurrentDC() == hdc, "wglGetCurrentContext, wglGetCurrentDC", 0);
    const char *ver = (const char *)glGetString(GL_VERSION);
    t_check(ver && ver[0] >= '1' && ver[0] <= '9' && ver[1] == '.', "glGetString(GL_VERSION)", 0);
    t_check(glGetString(GL_RENDERER) && glGetString(GL_VENDOR), "glGetString(GL_RENDERER, GL_VENDOR)", 0);

    /* ---- drawing: floats in, bytes out */
    glViewport(0, 0, 64, 64);
    glClearColor(1.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    t_check(pixel_at(5, 5) == 0xFF0000FFu, "glClear red, glReadPixels", pixel_at(5, 5));
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, 0, 32, 32);
    glClearColor(0.0f, 0.0f, 1.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
    t_check(pixel_at(5, 5) == 0x0000FFFFu && pixel_at(5, 60) == 0xFF0000FFu && pixel_at(40, 5) == 0xFF0000FFu,
            "glScissor: the bottom-left quadrant blue", pixel_at(5, 5));
    GLfloat cc[4] = { 0, 0, 0, 0 };
    glGetFloatv(GL_COLOR_CLEAR_VALUE, cc);
    t_check(cc[0] == 0.0f && cc[2] == 1.0f && cc[3] == 1.0f, "glGetFloatv(GL_COLOR_CLEAR_VALUE)", (unsigned long long)(cc[2] * 100));
    glClearDepth(0.25);
    GLdouble dv = 0;
    glGetDoublev(GL_DEPTH_CLEAR_VALUE, &dv);
    t_check(dv == 0.25, "glClearDepth(0.25), glGetDoublev", (unsigned long long)(dv * 100));
    GLint vp[4] = { 0, 0, 0, 0 };
    glGetIntegerv(GL_VIEWPORT, vp);
    t_check(vp[2] == 64 && vp[3] == 64, "glGetIntegerv(GL_VIEWPORT)", (unsigned long long)vp[2]);
    t_check(glIsEnabled(GL_SCISSOR_TEST) == GL_FALSE, "glIsEnabled: a GLboolean result", 0);
    t_check(glGetError() == GL_NO_ERROR, "glGetError: none", 0);
    glEnable(0x1234);
    t_check(glGetError() == GL_INVALID_ENUM, "glEnable(bad): GL_INVALID_ENUM", 0);

    /* ---- extensions */
    PGENBUFFERS gen = (PGENBUFFERS)wglGetProcAddress("glGenBuffers");
    PDELBUFFERS del = (PDELBUFFERS)wglGetProcAddress("glDeleteBuffers");
    t_check(gen != NULL && del != NULL, "wglGetProcAddress(glGenBuffers, glDeleteBuffers)", 0);
    GLuint buf = 0;
    if (gen) gen(1, &buf);
    t_check(buf != 0, "glGenBuffers", buf);
    if (del) del(1, &buf);
    t_check(wglGetProcAddress("glNoSuchFunctionWB") == NULL, "wglGetProcAddress(unknown): NULL", 0);
    PEXTSTR exts = (PEXTSTR)wglGetProcAddress("wglGetExtensionsStringARB");
    const char *wx = exts ? exts(hdc) : NULL;
    t_check(wx && has_word(wx, "WGL_ARB_create_context") && has_word(wx, "WGL_ARB_pixel_format"),
            "wglGetExtensionsStringARB: ARB_create_context, ARB_pixel_format", 0);
    PCHOOSEARB choose = (PCHOOSEARB)wglGetProcAddress("wglChoosePixelFormatARB");
    int iattr[] = { WGL_DRAW_TO_WINDOW_ARB, 1, WGL_SUPPORT_OPENGL_ARB, 1, WGL_DOUBLE_BUFFER_ARB, 1, WGL_DEPTH_BITS_ARB, 24, 0 };
    int fmts[8] = { 0 };
    UINT nf = 0;
    t_check(choose && choose(hdc, iattr, NULL, 8, fmts, &nf) && nf > 0 && fmts[0] > 0,
            "wglChoosePixelFormatARB", nf);

    PCREATECTX create = (PCREATECTX)wglGetProcAddress("wglCreateContextAttribsARB");
    int attrs[] = { WGL_CONTEXT_MAJOR_VERSION_ARB, 3, WGL_CONTEXT_MINOR_VERSION_ARB, 3,
                    WGL_CONTEXT_PROFILE_MASK_ARB, WGL_CONTEXT_CORE_PROFILE_BIT_ARB, 0 };
    HGLRC core = create ? create(hdc, NULL, attrs) : NULL;
    t_check(core != NULL, "wglCreateContextAttribsARB 3.3 core", GetLastError());
    t_check(wglMakeCurrent(hdc, core), "wglMakeCurrent(core)", GetLastError());
    GLint major = 0, mask = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &major);
    glGetIntegerv(GL_CONTEXT_PROFILE_MASK, &mask);
    t_check(major >= 3 && (mask & GL_CONTEXT_CORE_PROFILE_BIT), "core context: GL_MAJOR_VERSION >= 3, core profile", major);
    t_check(wglMakeCurrent(hdc, rc), "wglMakeCurrent back to the first context", GetLastError());

    /* ---- SwapBuffers: the frame shows up in the window */
    t_check(SwapBuffers(hdc), "SwapBuffers", GetLastError());
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
    COLORREF top = GetPixel(hdc, 5, 5), bottom = GetPixel(hdc, 5, 60);
    t_check(top == RGB(255, 0, 0) && bottom == RGB(0, 0, 255), "GetPixel after SwapBuffers: red top, blue bottom-left", top);

    /* ---- clean up */
    t_check(wglMakeCurrent(NULL, NULL), "wglMakeCurrent(NULL, NULL)", GetLastError());
    t_check(wglGetCurrentContext() == NULL, "wglGetCurrentContext: NULL", 0);
    t_check(wglDeleteContext(core) && wglDeleteContext(rc), "wglDeleteContext", GetLastError());
    t_check(!wglDeleteContext(rc), "wglDeleteContext twice fails", 0);
    ReleaseDC(hwnd, hdc);
    DestroyWindow(hwnd);
    ExitProcess(t_failures ? 1 : 0);
}
