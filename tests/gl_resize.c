/* gl_resize.c - phase 7c-6: a GL child window that follows its top-level's
 * size. The top-level is resized 20 times; its WM_SIZE moves the GL child
 * over the whole client area and draws a frame right away (blue, with a
 * one-pixel green border drawn with the scissor test). Every frame must
 * already have the new size: the corners of the back buffer are green, the
 * center blue, and after SwapBuffers the window shows the same (on Windows
 * within 100 ms: it presents asynchronously; here right away).
 *
 * Runs without a display (pbuffer and read-back); with one, the same frames
 * go to a Wayland subsurface. The output was checked against Windows 11.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "testlib.h"
#include <GL/gl.h>

TESTLIB_CRT

static HWND child;
static HDC cdc;
static int frames, bad_back, bad_window, bad_size;

static unsigned back_pixel(int x, int y)
{
    GLubyte px[4] = { 0, 0, 0, 0 };
    glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    return (unsigned)px[0] << 16 | (unsigned)px[1] << 8 | px[2];
}

static void draw(int w, int h)
{
    glViewport(0, 0, w, h);
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0.0f, 1.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glScissor(1, 1, w - 2, h - 2);
    glClearColor(0.0f, 0.0f, 1.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
    glFinish();
    frames++;
    if (back_pixel(0, 0) != 0x00FF00 || back_pixel(w - 1, h - 1) != 0x00FF00 ||
        back_pixel(w - 1, 0) != 0x00FF00 || back_pixel(w / 2, h / 2) != 0x0000FF)
        bad_back++;
    SwapBuffers(cdc);
    /* Windows presents asynchronously: give the frame up to 100 ms to show */
    for (int tries = 0;; tries++) {
        if (GetPixel(cdc, 0, 0) == RGB(0, 255, 0) && GetPixel(cdc, w - 1, h - 1) == RGB(0, 255, 0) &&
            GetPixel(cdc, w / 2, h / 2) == RGB(0, 0, 255))
            break;
        if (tries == 100) { bad_window++; break; }
        Sleep(1);
    }
}

static LRESULT CALLBACK top_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_SIZE && child && wglGetCurrentContext()) {
        int w = LOWORD(lp), h = HIWORD(lp);
        MoveWindow(child, 0, 0, w, h, FALSE);
        RECT r;
        GetClientRect(child, &r);
        if (r.right != w || r.bottom != h) bad_size++;
        draw(w, h);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static LRESULT CALLBACK child_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_ERASEBKGND) return 1;          /* GL owns every pixel */
    if (msg == WM_PAINT) { PAINTSTRUCT ps; BeginPaint(hwnd, &ps); EndPaint(hwnd, &ps); return 0; }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void pump(void)
{
    MSG m;
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
}

void start(void)
{
    HINSTANCE inst = GetModuleHandleW(NULL);
    WNDCLASSW wc = { 0 };
    wc.lpfnWndProc = top_proc;
    wc.hInstance = inst;
    wc.lpszClassName = L"WbGlTop";
    RegisterClassW(&wc);
    wc.lpfnWndProc = child_proc;
    wc.lpszClassName = L"WbGlChild";
    wc.style = CS_OWNDC;
    RegisterClassW(&wc);

    HWND top = CreateWindowExW(0, L"WbGlTop", L"gl resize", WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN,
                               100, 100, 120, 90, NULL, NULL, inst, NULL);
    child = CreateWindowExW(0, L"WbGlChild", L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
                            0, 0, 120, 90, top, NULL, inst, NULL);
    cdc = GetDC(child);
    pump();

    PIXELFORMATDESCRIPTOR pfd = { 0 };
    pfd.nSize = sizeof pfd;
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
    pfd.cDepthBits = 24;
    int fmt = ChoosePixelFormat(cdc, &pfd);
    t_check(fmt > 0 && SetPixelFormat(cdc, fmt, &pfd), "SetPixelFormat on the child", GetLastError());
    HGLRC rc = wglCreateContext(cdc);
    t_check(rc && wglMakeCurrent(cdc, rc), "wglCreateContext, wglMakeCurrent", GetLastError());
    draw(120, 90);
    t_check(bad_back == 0 && bad_window == 0, "first frame at 120x90", (unsigned long long)(bad_back * 10 + bad_window));

    /* ---- 20 sizes, drawn from the top-level's WM_SIZE */
    static const short sizes[20][2] = {
        { 160, 120 }, { 200, 150 }, { 90, 70 }, { 300, 40 }, { 41, 200 }, { 256, 256 }, { 257, 255 },
        { 64, 64 }, { 320, 240 }, { 33, 17 }, { 400, 300 }, { 401, 301 }, { 150, 150 }, { 80, 260 },
        { 260, 80 }, { 199, 99 }, { 100, 199 }, { 500, 120 }, { 120, 90 }, { 240, 180 },
    };
    frames = bad_back = bad_window = bad_size = 0;
    for (int i = 0; i < 20; i++) {
        SetWindowPos(top, NULL, 0, 0, sizes[i][0], sizes[i][1], SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        pump();
    }
    t_check(frames == 20, "WM_SIZE drew one frame per size", frames);
    t_check(bad_size == 0, "MoveWindow in WM_SIZE: the child has the new size", bad_size);
    t_check(bad_back == 0, "every frame at the new size (back buffer corners and center)", bad_back);
    t_check(bad_window == 0, "every frame shown at the new size (GetPixel after SwapBuffers)", bad_window);

    /* ---- the child resized on its own, drawn later from the message loop */
    SetWindowPos(child, NULL, 0, 0, 77, 55, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    pump();
    frames = bad_back = bad_window = 0;
    draw(77, 55);
    t_check(bad_back == 0 && bad_window == 0, "child resized alone: next frame at 77x55", (unsigned long long)(bad_back * 10 + bad_window));

    /* ---- released and made current again after a resize */
    wglMakeCurrent(NULL, NULL);
    SetWindowPos(child, NULL, 0, 0, 133, 66, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    t_check(wglMakeCurrent(cdc, rc), "wglMakeCurrent after a resize", GetLastError());
    frames = bad_back = bad_window = 0;
    draw(133, 66);
    t_check(bad_back == 0 && bad_window == 0, "made current after a resize: frame at 133x66", (unsigned long long)(bad_back * 10 + bad_window));

    wglMakeCurrent(NULL, NULL);
    wglDeleteContext(rc);
    ReleaseDC(child, cdc);
    DestroyWindow(top);
    ExitProcess(t_failures ? 1 : 0);
}
