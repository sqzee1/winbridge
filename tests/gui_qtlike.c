/* gui_qtlike.c - phase 7b: what Qt-style toolkits use from user32/gdi32
 * beyond the basics: regions and clip lists, polygon fill rules, paths,
 * rounded shapes, the world transform, non-client hit-testing, cursors and
 * icons, the clipboard, z-order, monitors, window properties, message hooks,
 * dwmapi and uxtheme. Runs without a display (WB_NO_DISPLAY=1).
 * Output must match tests/expected/gui_qtlike.out.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "testlib.h"
#include <dwmapi.h>
#include <uxtheme.h>

TESTLIB_CRT

#define RED   RGB(255, 0, 0)
#define WHITE RGB(255, 255, 255)

/* ---- a 64x64 memory DC ---- */
static HDC mem;
static HBITMAP bmp, oldbmp;

static void mem_open(void)
{
    HDC screen = GetDC(NULL);
    mem = CreateCompatibleDC(screen);
    ReleaseDC(NULL, screen);
    BITMAPINFO bi;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = 64;
    bi.bmiHeader.biHeight = -64;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void *bits;
    bmp = CreateDIBSection(mem, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    oldbmp = SelectObject(mem, bmp);
}

static void mem_clear(void)
{
    SelectClipRgn(mem, NULL);
    RECT all = { 0, 0, 64, 64 };
    FillRect(mem, &all, GetStockObject(WHITE_BRUSH));
}

static void mem_fill_red(void)
{
    RECT all = { 0, 0, 64, 64 };
    HBRUSH b = CreateSolidBrush(RED);
    FillRect(mem, &all, b);
    DeleteObject(b);
}

static int is(int x, int y, COLORREF c) { return GetPixel(mem, x, y) == c; }

static void regions(void)
{
    HRGN a = CreateRectRgn(0, 0, 10, 10), b = CreateRectRgn(5, 5, 20, 20), r = CreateRectRgn(0, 0, 0, 0);
    RECT box;
    t_check(CombineRgn(r, a, b, RGN_OR) == COMPLEXREGION && GetRgnBox(r, &box) == COMPLEXREGION &&
            box.left == 0 && box.top == 0 && box.right == 20 && box.bottom == 20, "CombineRgn OR + GetRgnBox", box.right);
    t_check(PtInRegion(r, 15, 15) && !PtInRegion(r, 15, 2), "PtInRegion on a union", 0);
    t_check(CombineRgn(r, a, b, RGN_AND) == SIMPLEREGION && GetRgnBox(r, &box) && box.left == 5 && box.right == 10, "CombineRgn AND", box.left);
    t_check(CombineRgn(r, a, b, RGN_DIFF) == COMPLEXREGION && !PtInRegion(r, 7, 7) && PtInRegion(r, 2, 7), "CombineRgn DIFF", 0);
    t_check(CombineRgn(r, a, b, RGN_XOR) == COMPLEXREGION && !PtInRegion(r, 7, 7) && PtInRegion(r, 12, 12), "CombineRgn XOR", 0);
    DWORD sz = GetRegionData(r, 0, NULL);
    t_check(sz == sizeof(RGNDATAHEADER) + 4 * sizeof(RECT), "GetRegionData size (4 bands)", sz);
    HRGN c = CreateRectRgn(0, 0, 0, 0);
    CombineRgn(c, r, NULL, RGN_COPY);
    t_check(EqualRgn(c, r), "RGN_COPY + EqualRgn", 0);
    OffsetRgn(c, 100, 0);
    t_check(!EqualRgn(c, r) && PtInRegion(c, 112, 12), "OffsetRgn", 0);
    HRGN e = CreateEllipticRgn(0, 0, 40, 40);
    t_check(PtInRegion(e, 20, 20) && !PtInRegion(e, 1, 1), "CreateEllipticRgn", 0);
    HRGN rr = CreateRoundRectRgn(0, 0, 40, 40, 16, 16);
    t_check(PtInRegion(rr, 20, 1) && !PtInRegion(rr, 0, 0), "CreateRoundRectRgn", 0);
    DeleteObject(a); DeleteObject(b); DeleteObject(r); DeleteObject(c); DeleteObject(e); DeleteObject(rr);
}

static void clipping(void)
{
    mem_clear();
    ExcludeClipRect(mem, 20, 20, 40, 40);
    mem_fill_red();
    SelectClipRgn(mem, NULL);
    t_check(is(30, 30, WHITE) && is(10, 10, RED) && is(50, 30, RED), "ExcludeClipRect makes a hole", GetPixel(mem, 30, 30));

    mem_clear();
    HRGN two = CreateRectRgn(0, 0, 10, 10), b = CreateRectRgn(30, 30, 40, 40);
    CombineRgn(two, two, b, RGN_OR);
    t_check(SelectClipRgn(mem, two) == COMPLEXREGION, "SelectClipRgn with two rectangles", 0);
    mem_fill_red();
    t_check(GetPixel(mem, 20, 20) == CLR_INVALID, "GetPixel outside the clip is CLR_INVALID", 0);
    SelectClipRgn(mem, two);
    SelectClipRgn(mem, NULL);
    t_check(is(5, 5, RED) && is(35, 35, RED) && is(20, 20, WHITE), "drawing follows a clip list", GetPixel(mem, 20, 20));
    SelectClipRgn(mem, two);
    RECT box;
    t_check(GetClipBox(mem, &box) == COMPLEXREGION && box.left == 0 && box.right == 40, "GetClipBox", box.right);

    HRGN got = CreateRectRgn(0, 0, 0, 0);
    t_check(GetClipRgn(mem, got) == 1 && EqualRgn(got, two), "GetClipRgn", 0);

    int saved = SaveDC(mem);
    IntersectClipRect(mem, 0, 0, 5, 5);
    t_check(GetClipBox(mem, &box) == SIMPLEREGION && box.right == 5, "IntersectClipRect", box.right);
    RestoreDC(mem, saved);
    t_check(GetClipBox(mem, &box) == COMPLEXREGION && box.right == 40, "RestoreDC brings the clip back", box.right);
    DeleteObject(two); DeleteObject(b); DeleteObject(got);

    mem_clear();
    HRGN fr = CreateRectRgn(10, 10, 20, 20);
    HBRUSH red = CreateSolidBrush(RED);
    FillRgn(mem, fr, red);
    t_check(is(15, 15, RED) && is(25, 15, WHITE), "FillRgn", 0);
    DeleteObject(fr);
    DeleteObject(red);
}

static void shapes(void)
{
    HBRUSH red = CreateSolidBrush(RED);
    HGDIOBJ ob = SelectObject(mem, red), op = SelectObject(mem, GetStockObject(NULL_PEN));
    /* a pentagram: the centre is inside with WINDING, outside with ALTERNATE */
    POINT star[5] = { { 32, 2 }, { 50, 60 }, { 3, 23 }, { 61, 23 }, { 14, 60 } };
    mem_clear();
    t_check(SetPolyFillMode(mem, ALTERNATE) == ALTERNATE, "SetPolyFillMode", 0);
    Polygon(mem, star, 5);
    t_check(is(32, 35, WHITE) && is(32, 10, RED), "Polygon ALTERNATE leaves the centre empty", GetPixel(mem, 32, 35));
    mem_clear();
    SetPolyFillMode(mem, WINDING);
    Polygon(mem, star, 5);
    t_check(is(32, 35, RED) && is(32, 10, RED) && GetPolyFillMode(mem) == WINDING, "Polygon WINDING fills the centre", GetPixel(mem, 32, 35));

    POINT two[8] = { { 0, 0 }, { 10, 0 }, { 10, 10 }, { 0, 10 }, { 20, 20 }, { 30, 20 }, { 30, 30 }, { 20, 30 } };
    INT counts[2] = { 4, 4 };
    mem_clear();
    PolyPolygon(mem, two, counts, 2);
    t_check(is(5, 5, RED) && is(25, 25, RED) && is(15, 15, WHITE), "PolyPolygon", 0);

    mem_clear();
    RoundRect(mem, 0, 0, 40, 40, 20, 20);
    t_check(is(20, 20, RED) && is(0, 0, WHITE) && is(20, 0, RED), "RoundRect has round corners", GetPixel(mem, 0, 0));
    mem_clear();
    Ellipse(mem, 0, 0, 40, 40);
    t_check(is(20, 20, RED) && is(2, 2, WHITE), "Ellipse", 0);

    /* paths */
    mem_clear();
    t_check(BeginPath(mem), "BeginPath", 0);
    MoveToEx(mem, 0, 0, NULL);
    LineTo(mem, 40, 0);
    LineTo(mem, 0, 40);
    CloseFigure(mem);
    t_check(EndPath(mem), "EndPath", 0);
    t_check(is(10, 10, WHITE), "lines inside a path are not drawn", 0);
    t_check(FillPath(mem) && is(5, 5, RED) && is(35, 35, WHITE), "FillPath", GetPixel(mem, 5, 5));

    BeginPath(mem);
    Rectangle(mem, 10, 10, 30, 20);
    EndPath(mem);
    HRGN pr = PathToRegion(mem);
    RECT box = { 0, 0, 0, 0 };
    t_check(pr && GetRgnBox(pr, &box) == SIMPLEREGION && box.left == 10 && box.top == 10 && box.right == 30 && box.bottom == 20,
            "PathToRegion", box.right);
    DeleteObject(pr);

    mem_clear();
    BeginPath(mem);
    Ellipse(mem, 0, 0, 40, 40);
    EndPath(mem);
    t_check(SelectClipPath(mem, RGN_COPY), "SelectClipPath", 0);
    mem_fill_red();
    SelectClipRgn(mem, NULL);
    t_check(is(20, 20, RED) && is(1, 1, WHITE), "drawing is clipped to the path", GetPixel(mem, 1, 1));

    /* a clip list longer than one drawing call's local list (about 120 bands) */
    HDC big = CreateCompatibleDC(mem);
    BITMAPINFO bi;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = 260;
    bi.bmiHeader.biHeight = -130;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void *bb;
    HBITMAP bigbmp = CreateDIBSection(big, &bi, DIB_RGB_COLORS, &bb, NULL, 0);
    HGDIOBJ oldbig = SelectObject(big, bigbmp);
    RECT all = { 0, 0, 260, 130 };
    FillRect(big, &all, GetStockObject(WHITE_BRUSH));
    BeginPath(big);
    Ellipse(big, 0, 0, 260, 130);
    EndPath(big);
    SelectClipPath(big, RGN_COPY);
    FillRect(big, &all, red);
    SelectClipRgn(big, NULL);
    t_check(GetPixel(big, 130, 65) == RED && GetPixel(big, 3, 3) == WHITE && GetPixel(big, 256, 126) == WHITE,
            "a clip path with more than 64 bands", GetPixel(big, 3, 3));
    SelectObject(big, oldbig);
    DeleteObject(bigbmp);

    /* bottom-up DIB section: row 0 of the drawing is the last row in memory */
    bi.bmiHeader.biWidth = 8;
    bi.bmiHeader.biHeight = 8;
    DWORD *up;
    HBITMAP upbmp = CreateDIBSection(big, &bi, DIB_RGB_COLORS, (void **)&up, NULL, 0);
    oldbig = SelectObject(big, upbmp);
    RECT top = { 0, 0, 8, 1 };
    FillRect(big, &top, red);
    t_check((up[7 * 8] & 0xFFFFFF) == 0xFF0000 && (up[0] & 0xFFFFFF) == 0, "bottom-up DIB section", up[0]);
    SelectObject(big, oldbig);
    DeleteObject(upbmp);
    DeleteDC(big);

    /* world transform: translation */
    mem_clear();
    t_check(SetGraphicsMode(mem, GM_ADVANCED) == GM_COMPATIBLE, "SetGraphicsMode", 0);
    XFORM xf = { 1, 0, 0, 1, 10, 5 };
    t_check(SetWorldTransform(mem, &xf), "SetWorldTransform", 0);
    RECT r = { 0, 0, 4, 4 };
    FillRect(mem, &r, red);
    ModifyWorldTransform(mem, NULL, MWT_IDENTITY);
    t_check(is(11, 6, RED) && is(1, 1, WHITE), "the world transform moves drawing", GetPixel(mem, 11, 6));
    SetGraphicsMode(mem, GM_COMPATIBLE);

    t_check(StartDocW(mem, NULL) <= 0, "StartDoc fails (no printers)", 0);

    SelectObject(mem, ob);
    SelectObject(mem, op);
    DeleteObject(red);
}

/* ---- hit-testing and the non-client area ---- */
static LRESULT g_ht = HTCLIENT;
static int got_close, got_setcursor, got_client_down, got_ncdown;

static LRESULT CALLBACK frame_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_NCHITTEST: return g_ht;
    case WM_SETCURSOR: got_setcursor++; break;
    case WM_LBUTTONDOWN: got_client_down++; return 0;
    case WM_NCLBUTTONDOWN: got_ncdown++; break;
    case WM_CLOSE: got_close++; return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void pump(void)
{
    MSG m;
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
}

static int hook_calls;
static LRESULT CALLBACK getmsg_hook(int code, WPARAM wp, LPARAM lp)
{
    if (code == HC_ACTION && ((MSG *)lp)->message == WM_USER + 7) hook_calls++;
    return CallNextHookEx(NULL, code, wp, lp);
}

static HWND a_win, b_win;

static void windows(void)
{
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = frame_proc;
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.lpszClassName = L"WbQtLike";
    t_check(RegisterClassExW(&wc) != 0, "RegisterClassExW", GetLastError());
    a_win = CreateWindowExW(0, L"WbQtLike", L"A", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 10, 10, 200, 150, NULL, NULL, NULL, NULL);
    b_win = CreateWindowExW(0, L"WbQtLike", L"B", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 50, 50, 200, 150, NULL, NULL, NULL, NULL);
    t_check(a_win && b_win, "two top-level windows", GetLastError());

    g_ht = HTCLIENT;
    PostMessageW(a_win, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(5, 5));
    pump();
    t_check(got_client_down == 1 && got_setcursor >= 1, "HTCLIENT: a client button message after WM_SETCURSOR", got_client_down);
    g_ht = HTCLOSE;
    PostMessageW(a_win, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(5, 5));
    PostMessageW(a_win, WM_LBUTTONUP, 0, MAKELPARAM(5, 5));
    pump();
    t_check(got_client_down == 1 && got_ncdown == 1, "a non-client hit becomes WM_NCLBUTTONDOWN", got_ncdown);
    t_check(got_close == 1, "HTCLOSE click: WM_SYSCOMMAND SC_CLOSE then WM_CLOSE", got_close);
    g_ht = HTCLIENT;

    /* cursors */
    HCURSOR arrow = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW), beam = LoadCursorW(NULL, (LPCWSTR)IDC_IBEAM);
    t_check(arrow && beam && arrow != beam && LoadCursorW(NULL, (LPCWSTR)IDC_ARROW) == arrow, "LoadCursor (system cursors)", 0);
    SetCursor(arrow);
    t_check(SetCursor(beam) == arrow && GetCursor() == beam, "SetCursor / GetCursor", 0);

    /* a 32-bit icon: 16x16 opaque red */
    BITMAPINFO bi;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = 16;
    bi.bmiHeader.biHeight = -16;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    DWORD *px;
    HBITMAP color = CreateDIBSection(mem, &bi, DIB_RGB_COLORS, (void **)&px, NULL, 0);
    for (int i = 0; i < 256; i++) px[i] = 0xFFFF0000;
    HBITMAP mask = CreateBitmap(16, 16, 1, 1, NULL);
    ICONINFO ii = { TRUE, 0, 0, mask, color };
    HICON icon = CreateIconIndirect(&ii);
    t_check(icon != NULL, "CreateIconIndirect", GetLastError());
    ICONINFO out;
    t_check(GetIconInfo(icon, &out) && out.fIcon && out.hbmColor, "GetIconInfo", 0);
    mem_clear();
    t_check(DrawIconEx(mem, 8, 8, icon, 16, 16, 0, NULL, DI_NORMAL) && is(10, 10, RED) && is(30, 30, WHITE), "DrawIconEx", GetPixel(mem, 10, 10));
    t_check(DestroyIcon(icon), "DestroyIcon", 0);
    DeleteObject(color); DeleteObject(mask);
    if (out.hbmColor) DeleteObject(out.hbmColor);
    if (out.hbmMask) DeleteObject(out.hbmMask);

    /* z-order: B was created last, so it is on top */
    t_check(GetWindow(b_win, GW_HWNDNEXT) == a_win || GetWindow(a_win, GW_HWNDPREV) == b_win, "the newest window is on top", 0);
    SetWindowPos(a_win, NULL, 20, 20, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    t_check(GetWindow(a_win, GW_HWNDPREV) == b_win, "SWP_NOZORDER keeps the order", 0);
    SetWindowPos(a_win, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    t_check(GetWindow(b_win, GW_HWNDPREV) == a_win, "HWND_TOP raises", 0);
    t_check(WindowFromPoint((POINT){ -10000, -10000 }) == NULL, "WindowFromPoint outside every window", 0);

    /* properties */
    t_check(SetPropW(a_win, L"QtProp", (HANDLE)0x55) && GetPropW(a_win, L"qtprop") == (HANDLE)0x55, "SetPropW / GetPropW", 0);
    t_check(RemovePropW(a_win, L"QtProp") == (HANDLE)0x55 && !GetPropW(a_win, L"QtProp"), "RemovePropW", 0);

    /* message hooks */
    HHOOK hk = SetWindowsHookExW(WH_GETMESSAGE, getmsg_hook, NULL, GetCurrentThreadId());
    t_check(hk != NULL, "SetWindowsHookExW(WH_GETMESSAGE)", GetLastError());
    PostMessageW(a_win, WM_USER + 7, 0, 0);
    pump();
    t_check(hook_calls == 1, "the hook sees posted messages", hook_calls);
    t_check(UnhookWindowsHookEx(hk), "UnhookWindowsHookEx", 0);
    PostMessageW(a_win, WM_USER + 7, 0, 0);
    pump();
    t_check(hook_calls == 1, "no calls after unhooking", hook_calls);

    /* monitors */
    HMONITOR mon = MonitorFromWindow(a_win, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi;
    mi.cbSize = sizeof mi;
    t_check(mon && GetMonitorInfoW(mon, &mi) && mi.rcMonitor.right > mi.rcMonitor.left && (mi.dwFlags & MONITORINFOF_PRIMARY),
            "MonitorFromWindow + GetMonitorInfoW", 0);
    t_check(MonitorFromPoint((POINT){ 0, 0 }, MONITOR_DEFAULTTOPRIMARY) == mon, "MonitorFromPoint", 0);

    /* dwmapi / uxtheme */
    BOOL comp = FALSE;
    t_check(DwmIsCompositionEnabled(&comp) == S_OK && comp, "DwmIsCompositionEnabled", 0);
    RECT fb;
    t_check(DwmGetWindowAttribute(a_win, DWMWA_EXTENDED_FRAME_BOUNDS, &fb, sizeof fb) == S_OK, "DwmGetWindowAttribute", 0);
    t_check(!IsThemeActive() && OpenThemeData(a_win, L"BUTTON") == NULL, "uxtheme: classic look", 0);

    DestroyWindow(a_win);
    DestroyWindow(b_win);
}

static void clipboard(void)
{
    t_check(OpenClipboard(NULL), "OpenClipboard", GetLastError());
    t_check(EmptyClipboard(), "EmptyClipboard", GetLastError());
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, 12);
    WCHAR *w = GlobalLock(g);
    const WCHAR src[] = L"hello";
    for (int i = 0; i < 6; i++) w[i] = src[i];
    GlobalUnlock(g);
    t_check(SetClipboardData(CF_UNICODETEXT, g) != NULL, "SetClipboardData(CF_UNICODETEXT)", GetLastError());
    CloseClipboard();

    t_check(IsClipboardFormatAvailable(CF_UNICODETEXT) && IsClipboardFormatAvailable(CF_TEXT), "CF_TEXT is synthesized", 0);
    OpenClipboard(NULL);
    const char *a = GlobalLock(GetClipboardData(CF_TEXT));
    t_check(a && a[0] == 'h' && a[4] == 'o' && a[5] == 0, "GetClipboardData(CF_TEXT)", 0);
    CloseClipboard();
    UINT f = RegisterClipboardFormatW(L"WbQtMime");
    t_check(f >= 0xC000 && RegisterClipboardFormatW(L"wbqtmime") == f, "RegisterClipboardFormatW", f);
}

void start(void)
{
    mem_open();
    regions();
    clipping();
    shapes();
    windows();
    clipboard();
    SelectObject(mem, oldbmp);
    DeleteObject(bmp);
    DeleteDC(mem);
    t_out(t_failures ? "gui_qtlike: FAILED\n" : "gui_qtlike: all passed\n");
    ExitProcess(t_failures ? 1 : 0);
}
