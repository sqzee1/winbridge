/* dpi_basic.c - phase 7c-4: DPI awareness, per-window DPI, scaled metrics
 * and WM_DPICHANGED, plus FindResource on the exe's own manifest.
 *
 * Runs without a display: the host's test hook (NtUserWbDpi
 * WB_DPI_TEST_SCALE) changes the scale of the one virtual output, as a
 * compositor would when the window moves to another monitor. It exists only
 * in WinBridge, so tests/expected/dpi_basic.out is written by hand from
 * Windows 10's documented behavior instead of recorded.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define _WIN32_WINNT 0x0A00
#include "testlib.h"
#include <shellscalingapi.h>

#ifndef WM_GETDPISCALEDSIZE
#define WM_GETDPISCALEDSIZE 0x02E4
#endif

TESTLIB_CRT

__declspec(dllimport) LONG NTAPI NtUserWbDpi(ULONG op, ULONG_PTR arg, PVOID out);
#define WB_DPI_TEST_SCALE 5

static int nscaled, nchanged;
static WPARAM scaled_wp, changed_wp;
static SIZE scaled_size;
static RECT changed_rect;
static HWND changed_hwnd;

static LRESULT CALLBACK proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_GETDPISCALEDSIZE:
        nscaled++;
        scaled_wp = wp;
        scaled_size = *(SIZE *)lp;
        return FALSE;                     /* take the linear scaling */
    case WM_DPICHANGED: {
        const RECT *r = (const RECT *)lp;
        nchanged++;
        changed_wp = wp;
        changed_rect = *r;
        changed_hwnd = hwnd;
        SetWindowPos(hwnd, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void pump(void)
{
    MSG m;
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
}

static HWND make_window(int x, int y)
{
    return CreateWindowExW(0, L"WbDpi", L"dpi", WS_OVERLAPPEDWINDOW, x, y, 400, 300, NULL, NULL, GetModuleHandleW(NULL), NULL);
}

static int has(const char *s, DWORD n, const char *w)
{
    DWORD k = (DWORD)t_strlen(w);
    for (DWORD i = 0; i + k <= n; i++) {
        DWORD j = 0;
        while (j < k && s[i + j] == w[j]) j++;
        if (j == k) return 1;
    }
    return 0;
}

static void resources(void)
{
    HRSRC r = FindResourceW(NULL, MAKEINTRESOURCEW(1), MAKEINTRESOURCEW(24));    /* RT_MANIFEST */
    t_check(r != NULL, "FindResourceW: the exe's manifest", GetLastError());
    DWORD n = r ? SizeofResource(NULL, r) : 0;
    const char *p = r ? LockResource(LoadResource(NULL, r)) : NULL;
    t_check(n > 0 && p && has(p, n, "assemblyIdentity"), "LoadResource, LockResource, SizeofResource", n);
    SetLastError(0);
    t_check(!FindResourceW(NULL, MAKEINTRESOURCEW(2), MAKEINTRESOURCEW(24)) && GetLastError() == ERROR_RESOURCE_NAME_NOT_FOUND,
            "FindResourceW: no such name", GetLastError());
    SetLastError(0);
    t_check(!FindResourceW(NULL, MAKEINTRESOURCEW(1), MAKEINTRESOURCEW(999)) && GetLastError() == ERROR_RESOURCE_TYPE_NOT_FOUND,
            "FindResourceW: no such type", GetLastError());
    t_check(FindResourceA(NULL, "#1", (LPCSTR)MAKEINTRESOURCEA(24)) == r, "FindResourceA with \"#1\"", 0);
}

void start(void)
{
    WNDCLASSW wc = { 0 };
    wc.lpfnWndProc = proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"WbDpi";
    RegisterClassW(&wc);

    resources();

    /* unaware (no dpi setting in the manifest) */
    t_check(GetAwarenessFromDpiAwarenessContext(GetThreadDpiAwarenessContext()) == DPI_AWARENESS_UNAWARE,
            "starts DPI unaware", 0);
    t_check(!IsProcessDPIAware() && GetDpiForSystem() == 96, "IsProcessDPIAware, GetDpiForSystem: 96", GetDpiForSystem());
    HWND a = make_window(100, 100);
    t_check(GetDpiForWindow(a) == 96, "GetDpiForWindow: 96", GetDpiForWindow(a));
    t_check(GetSystemMetrics(SM_CXSCREEN) == 1920 && GetSystemMetrics(SM_CYSCREEN) == 1080, "screen 1920x1080 at 100 %",
            (unsigned long long)GetSystemMetrics(SM_CXSCREEN));

    /* the output goes to 150 %: an unaware process still sees 96 DPI and a smaller screen */
    t_check(NtUserWbDpi(WB_DPI_TEST_SCALE, 180, NULL) == 0, "output scale 150 %", 0);
    pump();
    t_check(GetDpiForWindow(a) == 96 && GetDpiForSystem() == 96, "unaware: still 96 DPI", GetDpiForWindow(a));
    t_check(GetSystemMetrics(SM_CXSCREEN) == 1280 && GetSystemMetrics(SM_CYSCREEN) == 720, "unaware: screen in 96-DPI pixels",
            (unsigned long long)GetSystemMetrics(SM_CXSCREEN));
    t_check(nscaled == 0 && nchanged == 0, "unaware: no WM_DPICHANGED", nchanged);

    /* per monitor v2 */
    t_check(IsValidDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) &&
            !IsValidDpiAwarenessContext((DPI_AWARENESS_CONTEXT)(INT_PTR)-9), "IsValidDpiAwarenessContext", 0);
    t_check(SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2), "SetProcessDpiAwarenessContext(PMv2)",
            GetLastError());
    SetLastError(0);
    t_check(!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_SYSTEM_AWARE) && GetLastError() == ERROR_ACCESS_DENIED,
            "a second SetProcessDpiAwarenessContext: ERROR_ACCESS_DENIED", GetLastError());
    t_check(SetProcessDpiAwareness(PROCESS_SYSTEM_DPI_AWARE) == E_ACCESSDENIED, "SetProcessDpiAwareness: E_ACCESSDENIED", 0);
    PROCESS_DPI_AWARENESS pa = PROCESS_DPI_UNAWARE;
    t_check(GetProcessDpiAwareness(NULL, &pa) == S_OK && pa == PROCESS_PER_MONITOR_DPI_AWARE, "GetProcessDpiAwareness", pa);
    DPI_AWARENESS_CONTEXT tc = GetThreadDpiAwarenessContext();
    t_check(AreDpiAwarenessContextsEqual(tc, DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) &&
            !AreDpiAwarenessContextsEqual(tc, DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE) &&
            GetAwarenessFromDpiAwarenessContext(tc) == DPI_AWARENESS_PER_MONITOR_AWARE, "thread context: PMv2", 0);
    t_check(AreDpiAwarenessContextsEqual(GetWindowDpiAwarenessContext(a), tc), "GetWindowDpiAwarenessContext", 0);
    t_check(IsProcessDPIAware() && GetDpiForSystem() == 144, "system DPI 144", GetDpiForSystem());
    t_check(GetDpiFromDpiAwarenessContext(DPI_AWARENESS_CONTEXT_UNAWARE) == 96 &&
            GetDpiFromDpiAwarenessContext(tc) == 0, "GetDpiFromDpiAwarenessContext", 0);
    t_check(GetDpiForWindow(a) == 144, "GetDpiForWindow: 144", GetDpiForWindow(a));
    t_check(GetSystemMetrics(SM_CXSCREEN) == 1920 && GetSystemMetrics(SM_CYSCREEN) == 1080, "aware: screen in physical pixels",
            (unsigned long long)GetSystemMetrics(SM_CXSCREEN));
    t_check(GetSystemMetrics(SM_CXVSCROLL) == 26 && GetSystemMetrics(SM_CYCAPTION) == 35, "metrics at the system DPI",
            (unsigned long long)GetSystemMetrics(SM_CXVSCROLL));
    t_check(GetSystemMetricsForDpi(SM_CXVSCROLL, 192) == 34 && GetSystemMetricsForDpi(SM_CXVSCROLL, 96) == 17 &&
            GetSystemMetricsForDpi(SM_CXSCREEN, 192) == 1920, "GetSystemMetricsForDpi", 0);
    NONCLIENTMETRICSW ncm;
    memset(&ncm, 0, sizeof ncm);
    ncm.cbSize = sizeof ncm;
    t_check(SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0) && ncm.lfMessageFont.lfHeight == -18,
            "SPI_GETNONCLIENTMETRICS at 144 DPI", (unsigned long long)ncm.lfMessageFont.lfHeight);
    LOGFONTW lf;
    t_check(SystemParametersInfoForDpi(SPI_GETICONTITLELOGFONT, sizeof lf, &lf, 0, 192) && lf.lfHeight == -24,
            "SystemParametersInfoForDpi at 192 DPI", (unsigned long long)lf.lfHeight);
    HDC dc = GetDC(NULL);
    t_check(GetDeviceCaps(dc, LOGPIXELSX) == 144 && GetDeviceCaps(dc, LOGPIXELSY) == 144, "GetDeviceCaps LOGPIXELS",
            (unsigned long long)GetDeviceCaps(dc, LOGPIXELSX));
    ReleaseDC(NULL, dc);

    /* the output goes to 200 %: per-monitor windows are told */
    HWND b = make_window(200, 150);
    t_check(GetDpiForWindow(b) == 144, "a new window: 144", GetDpiForWindow(b));
    DestroyWindow(a);
    t_check(NtUserWbDpi(WB_DPI_TEST_SCALE, 240, NULL) == 0, "output scale 200 %", 0);
    pump();
    t_check(nscaled == 1 && scaled_wp == 192 && scaled_size.cx == 533 && scaled_size.cy == 400,
            "WM_GETDPISCALEDSIZE(192): 533x400", (unsigned long long)scaled_size.cx);
    t_check(nchanged == 1 && changed_hwnd == b && changed_wp == MAKEWPARAM(192, 192), "WM_DPICHANGED(192, 192)", changed_wp);
    t_check(changed_rect.left == 200 && changed_rect.top == 150 && changed_rect.right == 733 && changed_rect.bottom == 550,
            "suggested rect 200,150 533x400", (unsigned long long)changed_rect.right);
    RECT wr;
    GetWindowRect(b, &wr);
    t_check(wr.right - wr.left == 533 && wr.bottom - wr.top == 400, "the window took the suggested size",
            (unsigned long long)(wr.right - wr.left));
    t_check(GetDpiForWindow(b) == 192 && GetDpiForSystem() == 144, "window 192, system stays 144", GetDpiForWindow(b));
    UINT dx = 0, dy = 0;
    HMONITOR mon = MonitorFromWindow(b, MONITOR_DEFAULTTOPRIMARY);
    t_check(GetDpiForMonitor(mon, MDT_EFFECTIVE_DPI, &dx, &dy) == S_OK && dx == 192 && dy == 192, "GetDpiForMonitor", dx);
    DEVICE_SCALE_FACTOR sf = DEVICE_SCALE_FACTOR_INVALID;
    t_check(GetScaleFactorForMonitor(mon, &sf) == S_OK && sf == SCALE_200_PERCENT, "GetScaleFactorForMonitor", sf);
    DestroyWindow(b);

    t_out(t_failures ? "dpi_basic: FAILED\n" : "dpi_basic: all passed\n");
    ExitProcess(t_failures != 0);
}
