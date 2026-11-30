/* gui_demo7b.c - phase 7b manual demo: what Qt-style apps need.
 *   ./build/winbridge build/tests/gui_demo7b.exe [--auto]
 * - its own frame: the app answers WM_NCCALCSIZE, draws a title bar and
 *   does the hit-test (drag the bar, double-click it, drag the edges, the
 *   [x] button closes, [_] minimizes, [ ] maximizes)
 * - two overlapping child windows (sibling clipping, their own cursors:
 *   a hand on the green one, a text beam on the blue one)
 * - right click: a popup "menu" (xdg_popup) next to the pointer
 * - Ctrl+C copies the status line, Ctrl+V shows the clipboard text
 * - shapes: a WINDING star, a RoundRect, a path-clipped ellipse
 * --auto opens the popup after 2.5 s and quits after 6 s (for screenshots).
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include <windows.h>

void *memset(void *d, int c, size_t n) { unsigned char *p = d; while (n--) *p++ = (unsigned char)c; return d; }
void *memcpy(void *d, const void *s, size_t n) { unsigned char *p = d; const unsigned char *q = s; while (n--) *p++ = *q++; return d; }

#define BAR 32
#define EDGE 6

static HWND g_main, g_popup, g_green, g_blue;
static WCHAR status[160] = L"Ctrl+C copia esta linha, Ctrl+V mostra o clipboard, botão direito abre o popup";
static int hover_btn = -1;

static void out(const char *s)
{
    DWORD w, n = 0;
    while (s[n]) n++;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, n, &w, NULL);
}

static void set_status(const WCHAR *s)
{
    int i = 0;
    for (; s[i] && i < 159; i++) status[i] = s[i];
    status[i] = 0;
    InvalidateRect(g_main, NULL, FALSE);
}

/* title bar buttons, right to left: close, maximize, minimize */
static int button_at(HWND hwnd, int x, int y)
{
    RECT rc;
    GetClientRect(hwnd, &rc);
    if (y < 0 || y >= BAR) return -1;
    int i = (rc.right - x) / 46;
    return x < rc.right && i < 3 ? i : -1;
}

static void paint_main(HWND hwnd, HDC hdc)
{
    RECT rc;
    GetClientRect(hwnd, &rc);
    FillRect(hdc, &rc, GetStockObject(WHITE_BRUSH));

    /* title bar */
    HBRUSH bar = CreateSolidBrush(GetActiveWindow() == hwnd ? RGB(32, 32, 44) : RGB(90, 90, 100));
    RECT br = { 0, 0, rc.right, BAR };
    FillRect(hdc, &br, bar);
    DeleteObject(bar);
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, RGB(240, 240, 240));
    HFONT f = CreateFontW(-14, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, 0, 0, 0, 0, 0, L"Segoe UI");
    HGDIOBJ of = SelectObject(hdc, f);
    TextOutW(hdc, 12, 8, L"WinBridge 7b - moldura própria", 30);
    static const WCHAR *glyph[3] = { L"x", L"[ ]", L"_" };
    for (int i = 0; i < 3; i++) {
        RECT b = { rc.right - (i + 1) * 46, 0, rc.right - i * 46, BAR };
        if (hover_btn == i) {
            HBRUSH h = CreateSolidBrush(i == 0 ? RGB(196, 43, 28) : RGB(70, 70, 90));
            FillRect(hdc, &b, h);
            DeleteObject(h);
        }
        DrawTextW(hdc, glyph[i], -1, &b, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    SelectObject(hdc, of);
    DeleteObject(f);

    /* shapes */
    HBRUSH orange = CreateSolidBrush(RGB(240, 140, 20)), purple = CreateSolidBrush(RGB(130, 60, 200));
    HPEN pen = CreatePen(PS_SOLID, 2, RGB(40, 40, 40));
    HGDIOBJ ob = SelectObject(hdc, orange), op = SelectObject(hdc, pen);
    int ox = 330, oy = 60;
    POINT star[5] = { { ox + 60, oy }, { ox + 95, oy + 115 }, { ox, oy + 42 }, { ox + 120, oy + 42 }, { ox + 25, oy + 115 } };
    SetPolyFillMode(hdc, WINDING);
    Polygon(hdc, star, 5);
    SelectObject(hdc, purple);
    RoundRect(hdc, 470, 60, 600, 140, 30, 30);
    /* an ellipse used as a clip path, filled with stripes */
    BeginPath(hdc);
    Ellipse(hdc, 330, 190, 600, 300);
    EndPath(hdc);
    SaveDC(hdc);
    SelectClipPath(hdc, RGN_COPY);
    for (int y = 190; y < 300; y += 10) {
        RECT s = { 330, y, 600, y + 5 };
        FillRect(hdc, &s, purple);
    }
    RestoreDC(hdc, -1);
    SelectObject(hdc, ob);
    SelectObject(hdc, op);
    DeleteObject(orange); DeleteObject(purple); DeleteObject(pen);

    SetTextColor(hdc, RGB(20, 20, 20));
    RECT st = { 12, rc.bottom - 40, rc.right - 12, rc.bottom - 4 };
    DrawTextW(hdc, status, -1, &st, DT_LEFT | DT_WORDBREAK);
}

/* --auto: write a window's pixels to a .bmp (what we drew, before the compositor) */
static void dump(HWND hwnd, const char *path)
{
    RECT rc;
    GetClientRect(hwnd, &rc);
    int w = rc.right, h = rc.bottom;
    HDC src = GetDC(hwnd), mem = CreateCompatibleDC(src);
    BITMAPINFO bi;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = h;                     /* bottom-up, as .bmp files want */
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void *bits;
    HBITMAP bmp = CreateDIBSection(mem, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    HGDIOBJ old = SelectObject(mem, bmp);
    BitBlt(mem, 0, 0, w, h, src, 0, 0, SRCCOPY);
    SelectObject(mem, old);
    ReleaseDC(hwnd, src);
    HANDLE f = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (f != INVALID_HANDLE_VALUE) {
        BITMAPFILEHEADER fh;
        memset(&fh, 0, sizeof fh);
        fh.bfType = 0x4D42;
        fh.bfOffBits = sizeof fh + sizeof bi.bmiHeader;
        fh.bfSize = fh.bfOffBits + (DWORD)(w * h * 4);
        DWORD n;
        WriteFile(f, &fh, sizeof fh, &n, NULL);
        WriteFile(f, &bi.bmiHeader, sizeof bi.bmiHeader, &n, NULL);
        WriteFile(f, bits, (DWORD)(w * h * 4), &n, NULL);
        CloseHandle(f);
    }
    DeleteObject(bmp);
    DeleteDC(mem);
}

static void open_popup(int sx, int sy)
{
    if (!g_popup)
        g_popup = CreateWindowExW(WS_EX_TOOLWINDOW, L"WbDemoPopup", L"", WS_POPUP | WS_BORDER, sx, sy, 180, 96,
                                  g_main, NULL, NULL, NULL);
    SetWindowPos(g_popup, HWND_TOP, sx, sy, 180, 96, SWP_SHOWWINDOW);
}

static void copy_status(void)
{
    if (!OpenClipboard(g_main)) return;
    EmptyClipboard();
    int n = lstrlenW(status) + 1;
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, n * 2);
    WCHAR *w = GlobalLock(g);
    memcpy(w, status, n * 2);
    GlobalUnlock(g);
    SetClipboardData(CF_UNICODETEXT, g);
    CloseClipboard();
    set_status(L"copiado para o clipboard");
}

static void paste(void)
{
    if (!OpenClipboard(g_main)) return;
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    const WCHAR *w = h ? GlobalLock(h) : NULL;
    WCHAR buf[160] = L"clipboard: ";
    int k = 11;
    if (w) for (int i = 0; w[i] && k < 159; i++) buf[k++] = w[i] < 32 ? L' ' : w[i];
    else { const WCHAR *e = L"(vazio)"; for (int i = 0; e[i]; i++) buf[k++] = e[i]; }
    buf[k] = 0;
    if (h) GlobalUnlock(h);
    CloseClipboard();
    set_status(buf);
}

static LRESULT CALLBACK main_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_NCCALCSIZE:
        return 0;                                      /* the client area is the whole window */
    case WM_NCHITTEST: {
        POINT p = { (short)LOWORD(lp), (short)HIWORD(lp) };
        ScreenToClient(hwnd, &p);
        RECT rc;
        GetClientRect(hwnd, &rc);
        int l = p.x < EDGE, r = p.x >= rc.right - EDGE, t = p.y < EDGE, b = p.y >= rc.bottom - EDGE;
        if (!IsZoomed(hwnd)) {
            if (t && l) return HTTOPLEFT;
            if (t && r) return HTTOPRIGHT;
            if (b && l) return HTBOTTOMLEFT;
            if (b && r) return HTBOTTOMRIGHT;
            if (l) return HTLEFT;
            if (r) return HTRIGHT;
            if (t) return HTTOP;
            if (b) return HTBOTTOM;
        }
        int btn = button_at(hwnd, p.x, p.y);
        if (btn == 0) return HTCLOSE;
        if (btn == 1) return HTMAXBUTTON;
        if (btn == 2) return HTMINBUTTON;
        if (p.y < BAR) return HTCAPTION;
        return HTCLIENT;
    }
    case WM_NCMOUSEMOVE: {
        int b = wp == HTCLOSE ? 0 : wp == HTMAXBUTTON ? 1 : wp == HTMINBUTTON ? 2 : -1;
        if (b != hover_btn) {
            hover_btn = b;
            RECT r = { 0, 0, 4000, BAR };
            InvalidateRect(hwnd, &r, FALSE);
            TRACKMOUSEEVENT tme = { sizeof tme, TME_LEAVE | TME_NONCLIENT, hwnd, 0 };
            TrackMouseEvent(&tme);
        }
        break;
    }
    case WM_NCMOUSELEAVE:
    case WM_MOUSEMOVE:
        if (hover_btn != -1) { hover_btn = -1; RECT r = { 0, 0, 4000, BAR }; InvalidateRect(hwnd, &r, FALSE); }
        break;
    case WM_ACTIVATE:
        InvalidateRect(hwnd, NULL, FALSE);
        break;
    case WM_SIZE:
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    case WM_RBUTTONUP: {
        POINT p = { (short)LOWORD(lp), (short)HIWORD(lp) };
        ClientToScreen(hwnd, &p);
        open_popup(p.x, p.y);
        return 0;
    }
    case WM_LBUTTONDOWN:
        if (g_popup) ShowWindow(g_popup, SW_HIDE);
        return 0;
    case WM_KEYDOWN:
        if (GetKeyState(VK_CONTROL) < 0 && wp == 'C') copy_status();
        else if (GetKeyState(VK_CONTROL) < 0 && wp == 'V') paste();
        else if (wp == VK_ESCAPE) { if (g_popup && IsWindowVisible(g_popup)) ShowWindow(g_popup, SW_HIDE); else DestroyWindow(hwnd); }
        return 0;
    case WM_TIMER:
        if (wp == 1) { RECT r; GetWindowRect(g_green, &r); open_popup(r.left + 40, r.top + 40); KillTimer(hwnd, 1); SetTimer(hwnd, 3, 800, NULL); }
        if (wp == 3) { KillTimer(hwnd, 3); dump(g_main, "build/demo7b_main.bmp"); dump(g_popup, "build/demo7b_popup.bmp"); out("dumped\n"); }
        if (wp == 2) DestroyWindow(hwnd);
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        paint_main(hwnd, hdc);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static LRESULT CALLBACK child_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        HBRUSH b = CreateSolidBrush((COLORREF)GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        FillRect(hdc, &rc, b);
        DeleteObject(b);
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, RGB(255, 255, 255));
        WCHAR name[32];
        GetWindowTextW(hwnd, name, 32);
        DrawTextW(hdc, name, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_LBUTTONDOWN: {
        WCHAR s[80], name[32];
        GetWindowTextW(hwnd, name, 32);
        wsprintfW(s, L"clique no filho %s em %d,%d", name, (int)(short)LOWORD(lp), (int)(short)HIWORD(lp));
        set_status(s);
        return 0;
    }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static LRESULT CALLBACK popup_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    static const WCHAR *items[3] = { L"Copiar", L"Colar", L"Fechar popup" };
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        FillRect(hdc, &rc, (HBRUSH)(COLOR_MENU + 1));
        SetBkMode(hdc, TRANSPARENT);
        for (int i = 0; i < 3; i++) TextOutW(hdc, 12, 8 + i * 28, items[i], lstrlenW(items[i]));
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_LBUTTONUP: {
        int i = (short)HIWORD(lp) / 28;
        ShowWindow(hwnd, SW_HIDE);
        if (i == 0) copy_status();
        else if (i == 1) paste();
        return 0;
    }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static HWND child(const WCHAR *name, COLORREF c, int x, int y, LPCWSTR cursor)
{
    HWND h = CreateWindowExW(0, L"WbDemoChild", name, WS_CHILD | WS_VISIBLE, x, y, 200, 130, g_main, NULL, NULL, NULL);
    SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)c);
    SetClassLongPtrW(h, GCLP_HCURSOR, (LONG_PTR)LoadCursorW(NULL, cursor));
    return h;
}

void start(void)
{
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = main_proc;
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.lpszClassName = L"WbDemo7b";
    RegisterClassExW(&wc);
    wc.lpfnWndProc = child_proc;
    wc.lpszClassName = L"WbDemoChild";
    RegisterClassExW(&wc);
    wc.lpfnWndProc = popup_proc;
    wc.style = CS_DROPSHADOW;
    wc.lpszClassName = L"WbDemoPopup";
    RegisterClassExW(&wc);

    g_main = CreateWindowExW(0, L"WbDemo7b", L"WinBridge - demo 7b", WS_OVERLAPPEDWINDOW,
                             CW_USEDEFAULT, CW_USEDEFAULT, 640, 400, NULL, NULL, NULL, NULL);
    if (!g_main) ExitProcess(1);
    /* the green child is created first, the blue one overlaps it from above */
    g_green = child(L"verde (mão)", RGB(30, 150, 70), 30, 60, (LPCWSTR)IDC_HAND);
    g_blue = child(L"azul (texto)", RGB(30, 90, 200), 110, 140, (LPCWSTR)IDC_IBEAM);
    ShowWindow(g_main, SW_SHOW);

    HMONITOR mon = MonitorFromWindow(g_main, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi;
    mi.cbSize = sizeof mi;
    DEVMODEW dm;
    memset(&dm, 0, sizeof dm);
    dm.dmSize = sizeof dm;
    if (GetMonitorInfoW(mon, &mi) && EnumDisplaySettingsW(NULL, ENUM_CURRENT_SETTINGS, &dm)) {
        char s[96];
        wsprintfA(s, "monitor: %dx%d @ %d Hz\n", (int)(mi.rcMonitor.right - mi.rcMonitor.left),
                  (int)(mi.rcMonitor.bottom - mi.rcMonitor.top), (int)dm.dmDisplayFrequency);
        out(s);
    }

    const WCHAR *cl = GetCommandLineW();
    for (int i = 0; cl[i]; i++)
        if (cl[i] == L'-' && cl[i + 1] == L'-' && cl[i + 2] == L'a') { SetTimer(g_main, 1, 2500, NULL); SetTimer(g_main, 2, 6000, NULL); break; }

    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    out("fim\n");
    ExitProcess((UINT)m.wParam);
}
