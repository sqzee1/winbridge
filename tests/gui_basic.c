/* gui_basic.c - phase 7a: window classes, windows, messages (posted, sent,
 * cross-thread, quit), timers, painting into the window surface, GDI on
 * memory DCs, text and ANSI windows. Runs without a display
 * (WB_NO_DISPLAY=1 in `make test`): windows have pixels but stay off screen.
 * Output must match tests/expected/gui_basic.out.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "testlib.h"

TESTLIB_CRT

/* ---- message log ---- */
static UINT log_msgs[64];
static int nlog, logging;
static void log_reset(void) { nlog = 0; logging = 1; }
static int log_is(const UINT *want, int n)
{
    if (nlog != n) return 0;
    for (int i = 0; i < n; i++) if (log_msgs[i] != want[i]) return 0;
    return 1;
}

static void *create_param;
static int saw_param, child_destroyed, parent_destroy_first, painted, timer_proc_calls;
static WPARAM last_user1;

static LRESULT CALLBACK main_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (logging && nlog < 64 && msg != WM_GETTEXT && msg != WM_GETTEXTLENGTH) log_msgs[nlog++] = msg;
    switch (msg) {
    case WM_CREATE:
        saw_param = ((CREATESTRUCTW *)lp)->lpCreateParams == create_param;
        return 0;
    case WM_USER + 1: last_user1 = wp; return 0;
    case WM_USER + 3: return (LRESULT)(wp * 2);
    case WM_USER + 4: return (LRESULT)(wp * 2);
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT r = { 10, 10, 50, 50 };
        HBRUSH red = CreateSolidBrush(RGB(255, 0, 0));
        FillRect(hdc, &r, red);
        DeleteObject(red);
        EndPaint(hwnd, &ps);
        painted++;
        return 0;
    }
    case WM_DESTROY:
        if (!child_destroyed) parent_destroy_first = 1;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static LRESULT CALLBACK child_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_DESTROY) child_destroyed = 1;
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static char ansi_seen[64];
static int ansi_create_ok;
static LRESULT CALLBACK ansi_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_CREATE) {
        const char *n = ((CREATESTRUCTA *)lp)->lpszName;
        ansi_create_ok = n && n[0] == 'a' && n[1] == 'n' && n[2] == 's' && n[3] == 'i' && !n[4];
    }
    if (msg == WM_SETTEXT && lp) {
        const char *s = (const char *)lp;
        int i = 0;
        while (s[i] && i < 63) { ansi_seen[i] = s[i]; i++; }
        ansi_seen[i] = 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

static void CALLBACK timer_cb(HWND hwnd, UINT msg, UINT_PTR id, DWORD time)
{
    (void)hwnd; (void)msg; (void)id; (void)time;
    timer_proc_calls++;
}

static HWND g_main;
static LRESULT thread_result = -1;

static DWORD WINAPI sender(LPVOID arg)
{
    (void)arg;
    thread_result = SendMessageW(g_main, WM_USER + 4, 21, 0);
    PostMessageW(g_main, WM_USER + 5, (WPARAM)thread_result, 0);
    return 0;
}

static int wstreq(const WCHAR *a, const WCHAR *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }

static void classes_and_windows(void)
{
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = main_proc;
    wc.cbWndExtra = 16;
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = L"WbTestMain";
    ATOM a = RegisterClassExW(&wc);
    t_check(a != 0, "RegisterClassExW", GetLastError());
    t_check(!RegisterClassExW(&wc) && GetLastError() == ERROR_CLASS_ALREADY_EXISTS, "a second RegisterClassExW fails", GetLastError());
    WNDCLASSEXW got;
    got.cbSize = sizeof got;
    t_check(GetClassInfoExW(NULL, L"wbtestmain", &got) && got.lpfnWndProc == main_proc && got.cbWndExtra == 16,
            "GetClassInfoExW (case-insensitive name)", 0);

    wc.lpfnWndProc = child_proc;
    wc.cbWndExtra = 0;
    wc.lpszClassName = L"WbTestChild";
    t_check(RegisterClassExW(&wc) != 0, "RegisterClassExW (child class)", GetLastError());

    create_param = (void *)0x1234;
    log_reset();
    HWND h = CreateWindowExW(0, L"WbTestMain", L"Main window", WS_OVERLAPPEDWINDOW, 100, 100, 300, 200,
                             NULL, NULL, NULL, create_param);
    logging = 0;
    g_main = h;
    t_check(h != NULL, "CreateWindowExW", GetLastError());
    static const UINT create_seq[] = { WM_GETMINMAXINFO, WM_NCCREATE, WM_NCCALCSIZE, WM_CREATE, WM_SIZE, WM_MOVE };
    t_check(log_is(create_seq, 6), "creation messages in order", (unsigned long long)nlog);
    t_check(saw_param, "WM_CREATE carries lpCreateParams", 0);
    RECT rc;
    t_check(GetClientRect(h, &rc) && rc.right == 300 && rc.bottom == 200, "GetClientRect", (unsigned long long)rc.right);
    t_check(GetWindowRect(h, &rc) && rc.left == 100 && rc.top == 100, "GetWindowRect", (unsigned long long)rc.left);
    t_check(IsWindow(h) && !IsWindowVisible(h), "IsWindow, not visible yet", 0);

    WCHAR buf[64];
    t_check(GetWindowTextW(h, buf, 64) == 11 && wstreq(buf, L"Main window"), "GetWindowTextW", 0);
    t_check(SetWindowTextW(h, L"Renamed") && GetWindowTextLengthW(h) == 7, "SetWindowTextW", 0);
    t_check(GetWindowTextW(h, buf, 4) == 3 && wstreq(buf, L"Ren"), "GetWindowTextW truncates", 0);

    SetWindowLongPtrW(h, GWLP_USERDATA, 0x55AA);
    t_check(GetWindowLongPtrW(h, GWLP_USERDATA) == 0x55AA, "GWLP_USERDATA", 0);
    SetWindowLongPtrW(h, 8, 0x1122334455667788LL);
    t_check(GetWindowLongPtrW(h, 8) == 0x1122334455667788LL, "window extra bytes", 0);
    t_check(GetClassLongPtrW(h, GCLP_HBRBACKGROUND) == COLOR_WINDOW + 1, "GetClassLongPtrW(GCLP_HBRBACKGROUND)", 0);
    t_check(GetClassNameW(h, buf, 64) == 10 && wstreq(buf, L"WbTestMain"), "GetClassNameW", 0);
    DWORD pid = 0;
    t_check(GetWindowThreadProcessId(h, &pid) == GetCurrentThreadId() && pid == GetCurrentProcessId(), "GetWindowThreadProcessId", 0);
    t_check(SetWindowPos(h, NULL, 0, 0, 320, 240, SWP_NOMOVE | SWP_NOZORDER) && GetClientRect(h, &rc) && rc.right == 320 && rc.bottom == 240,
            "SetWindowPos resizes", (unsigned long long)rc.right);

    HWND c = CreateWindowExW(0, L"WbTestChild", NULL, WS_CHILD | WS_VISIBLE, 5, 5, 40, 40, h, (HMENU)7, NULL, NULL);
    t_check(c && GetParent(c) == h && IsChild(h, c) && GetDlgCtrlID(c) == 7, "child window", GetLastError());
    t_check(GetWindow(h, GW_CHILD) == c, "GetWindow(GW_CHILD)", 0);
    t_check(!CreateWindowExW(0, L"WbTestChild", NULL, WS_CHILD, 0, 0, 1, 1, NULL, NULL, NULL, NULL), "a child without a parent fails", 0);
    t_check(!CreateWindowExW(0, L"NoSuchClass", NULL, 0, 0, 0, 1, 1, NULL, NULL, NULL, NULL) && GetLastError() == ERROR_CLASS_DOES_NOT_EXIST,
            "an unknown class fails", GetLastError());
}

static void messages(void)
{
    HWND h = g_main;
    MSG m;
    /* drain what showing/creating may have queued */
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) DispatchMessageW(&m);

    PostMessageW(h, WM_USER + 1, 7, 8);
    PostMessageW(h, WM_USER + 2, 0, 0);
    t_check(PeekMessageW(&m, NULL, 0, 0, PM_NOREMOVE) && m.message == WM_USER + 1, "PeekMessage(PM_NOREMOVE) sees the first post", m.message);
    t_check(GetMessageW(&m, NULL, 0, 0) > 0 && m.message == WM_USER + 1 && m.hwnd == h && m.wParam == 7 && m.lParam == 8,
            "GetMessage returns the posts in order", m.message);
    DispatchMessageW(&m);
    t_check(last_user1 == 7, "DispatchMessage calls the window procedure", last_user1);
    t_check(PeekMessageW(&m, NULL, WM_USER + 2, WM_USER + 2, PM_REMOVE) && m.message == WM_USER + 2, "PeekMessage with a filter", m.message);
    t_check(!PeekMessageW(&m, NULL, 0, 0, PM_REMOVE), "queue empty", m.message);

    PostThreadMessageW(GetCurrentThreadId(), WM_USER + 6, 1, 2);
    t_check(GetMessageW(&m, NULL, 0, 0) > 0 && m.message == WM_USER + 6 && m.hwnd == NULL, "PostThreadMessage", m.message);

    t_check(SendMessageW(h, WM_USER + 3, 5, 0) == 10, "SendMessage (same thread)", 0);

    /* another thread sends to our window: served while we wait in GetMessage */
    HANDLE t = CreateThread(NULL, 0, sender, NULL, 0, NULL);
    int got = 0;
    while (!got && GetMessageW(&m, NULL, 0, 0) > 0) {
        if (m.message == WM_USER + 5) got = 1;
        else DispatchMessageW(&m);
    }
    WaitForSingleObject(t, 5000);
    CloseHandle(t);
    t_check(got && thread_result == 42 && m.wParam == 42, "SendMessage from another thread", (unsigned long long)thread_result);

    PostQuitMessage(3);
    PostMessageW(h, WM_USER + 1, 9, 0);
    t_check(GetMessageW(&m, NULL, 0, 0) > 0 && m.message == WM_USER + 1, "posted messages before WM_QUIT", m.message);
    t_check(GetMessageW(&m, NULL, 0, 0) == 0 && m.message == WM_QUIT && m.wParam == 3, "WM_QUIT ends GetMessage", m.wParam);

    t_check(GetQueueStatus(QS_ALLINPUT) == 0, "GetQueueStatus: empty", GetQueueStatus(QS_ALLINPUT));
    PostMessageW(h, WM_USER + 1, 0, 0);
    t_check(HIWORD(GetQueueStatus(QS_POSTMESSAGE)) & QS_POSTMESSAGE, "GetQueueStatus: posted message", 0);
    DWORD w = MsgWaitForMultipleObjects(0, NULL, FALSE, 0, QS_ALLINPUT);
    t_check(w == WAIT_OBJECT_0, "MsgWaitForMultipleObjects sees the queue", w);
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
    w = MsgWaitForMultipleObjects(0, NULL, FALSE, 30, QS_ALLINPUT);
    t_check(w == WAIT_TIMEOUT, "MsgWaitForMultipleObjects times out on an empty queue", w);
}

static void timers(void)
{
    HWND h = g_main;
    MSG m;
    t_check(SetTimer(h, 1, 20, NULL) == 1, "SetTimer", 0);
    DWORD start = GetTickCount();
    int ticks = 0;
    while (ticks < 2 && GetTickCount() - start < 3000 && GetMessageW(&m, NULL, 0, 0) > 0)
        if (m.message == WM_TIMER && m.wParam == 1) ticks++;
    t_check(ticks == 2, "two WM_TIMER ticks", (unsigned long long)ticks);
    t_check(KillTimer(h, 1) && !KillTimer(h, 1), "KillTimer", 0);

    UINT_PTR id = SetTimer(NULL, 0, 10, timer_cb);
    t_check(id != 0, "thread timer with a callback", 0);
    DWORD w = MsgWaitForMultipleObjects(0, NULL, FALSE, 2000, QS_TIMER);
    t_check(w == WAIT_OBJECT_0, "MsgWaitForMultipleObjects wakes for a timer", w);
    start = GetTickCount();
    while (!timer_proc_calls && GetTickCount() - start < 3000 && GetMessageW(&m, NULL, 0, 0) > 0) DispatchMessageW(&m);
    t_check(timer_proc_calls > 0, "DispatchMessage runs the TIMERPROC", 0);
    KillTimer(NULL, id);
}

static void painting(void)
{
    HWND h = g_main;
    MSG m;
    t_check(!ShowWindow(h, SW_SHOW) && IsWindowVisible(h), "ShowWindow", 0);
    t_check(GetActiveWindow() == h && GetFocus() == h, "shown window is active and focused", 0);
    RECT r;
    t_check(GetUpdateRect(h, &r, FALSE) && r.right == 320 && r.bottom == 240, "a shown window needs painting", (unsigned long long)r.right);
    UpdateWindow(h);
    t_check(painted == 1 && !GetUpdateRect(h, NULL, FALSE), "UpdateWindow paints and validates", (unsigned long long)painted);

    HDC hdc = GetDC(h);
    t_check(hdc != NULL, "GetDC", 0);
    t_check(GetPixel(hdc, 20, 20) == RGB(255, 0, 0), "WM_PAINT drew into the window", GetPixel(hdc, 20, 20));
    t_check(GetPixel(hdc, 200, 150) == GetSysColor(COLOR_WINDOW), "WM_ERASEBKGND filled the class brush", GetPixel(hdc, 200, 150));
    ReleaseDC(h, hdc);

    RECT part = { 0, 0, 30, 30 };
    InvalidateRect(h, &part, FALSE);
    t_check(GetUpdateRect(h, &r, FALSE) && r.right == 30, "InvalidateRect", (unsigned long long)r.right);
    int got_paint = 0;
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {
        if (m.message == WM_PAINT && m.hwnd == h) got_paint = 1;
        DispatchMessageW(&m);
    }
    t_check(got_paint && painted == 2, "WM_PAINT comes from the queue", (unsigned long long)painted);
}

static void gdi(void)
{
    BITMAPINFO bi;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = 64;
    bi.bmiHeader.biHeight = -64;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void *bits = NULL;
    HBITMAP bmp = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    t_check(bmp && bits, "CreateDIBSection", 0);
    HDC dc = CreateCompatibleDC(NULL);
    HGDIOBJ oldbmp = SelectObject(dc, bmp);
    t_check(dc && oldbmp, "memory DC", 0);
    PatBlt(dc, 0, 0, 64, 64, WHITENESS);
    t_check(((DWORD *)bits)[0] == 0xFFFFFF && GetPixel(dc, 63, 63) == RGB(255, 255, 255), "PatBlt WHITENESS", ((DWORD *)bits)[0]);

    HBRUSH red = CreateSolidBrush(RGB(255, 0, 0));
    HGDIOBJ oldbr = SelectObject(dc, red);
    HGDIOBJ oldpen = SelectObject(dc, GetStockObject(BLACK_PEN));
    Rectangle(dc, 4, 4, 20, 20);
    t_check(GetPixel(dc, 4, 10) == 0 && GetPixel(dc, 10, 10) == RGB(255, 0, 0) && GetPixel(dc, 20, 10) == RGB(255, 255, 255),
            "Rectangle: pen border, brush inside, right edge excluded", GetPixel(dc, 10, 10));
    MoveToEx(dc, 30, 2, NULL);
    LineTo(dc, 40, 2);
    t_check(GetPixel(dc, 30, 2) == 0 && GetPixel(dc, 39, 2) == 0 && GetPixel(dc, 40, 2) == RGB(255, 255, 255), "LineTo excludes the end point", 0);
    Ellipse(dc, 30, 30, 50, 50);
    t_check(GetPixel(dc, 40, 40) == RGB(255, 0, 0) && GetPixel(dc, 30, 30) == RGB(255, 255, 255), "Ellipse", GetPixel(dc, 40, 40));
    SetPixel(dc, 60, 60, RGB(1, 2, 3));
    t_check(GetPixel(dc, 60, 60) == RGB(1, 2, 3) && ((DWORD *)bits)[60 * 64 + 60] == 0x010203, "SetPixel writes BGRX", ((DWORD *)bits)[60 * 64 + 60]);
    SelectObject(dc, oldbr);
    SelectObject(dc, oldpen);
    DeleteObject(red);

    HDC dc2 = CreateCompatibleDC(dc);
    HBITMAP bmp2 = CreateCompatibleBitmap(dc, 64, 64);
    SelectObject(dc2, bmp2);
    BitBlt(dc2, 0, 0, 64, 64, dc, 0, 0, SRCCOPY);
    t_check(GetPixel(dc2, 10, 10) == RGB(255, 0, 0) && GetPixel(dc2, 60, 60) == RGB(1, 2, 3), "BitBlt", GetPixel(dc2, 10, 10));
    BitBlt(dc2, 0, 0, 64, 64, NULL, 0, 0, DSTINVERT);
    t_check(GetPixel(dc2, 10, 10) == RGB(0, 255, 255), "BitBlt DSTINVERT", GetPixel(dc2, 10, 10));
    DeleteDC(dc2);
    DeleteObject(bmp2);

    /* text: needs FreeType (winbridge-gui.so), not a display */
    SIZE sz = { 0, 0 };
    TEXTMETRICW tm;
    t_check(GetTextExtentPoint32W(dc, L"Hello", 5, &sz) && sz.cx > 10 && sz.cy > 5, "GetTextExtentPoint32W", (unsigned long long)sz.cx);
    t_check(GetTextMetricsW(dc, &tm) && tm.tmHeight == sz.cy && tm.tmAscent + tm.tmDescent == tm.tmHeight, "GetTextMetricsW", (unsigned long long)tm.tmHeight);
    PatBlt(dc, 0, 0, 64, 64, WHITENESS);
    SetBkMode(dc, TRANSPARENT);
    TextOutW(dc, 2, 2, L"Wg", 2);
    int dark = 0;
    for (int i = 0; i < 64 * 64; i++) if ((((DWORD *)bits)[i] & 0xFF) < 0x80) dark++;
    t_check(dark > 10, "TextOutW draws glyphs", (unsigned long long)dark);
    RECT tr = { 0, 0, 1000, 0 };
    int th = DrawTextW(dc, L"one\ntwo", -1, &tr, DT_CALCRECT);
    t_check(th == 2 * tm.tmHeight && tr.bottom == th && tr.right > 0, "DrawText DT_CALCRECT, two lines", (unsigned long long)th);

    SelectObject(dc, oldbmp);
    DeleteDC(dc);
    t_check(DeleteObject(bmp), "DeleteObject(bitmap)", 0);
}

static void ansi(void)
{
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = ansi_proc;
    wc.lpszClassName = "WbTestAnsi";
    t_check(RegisterClassA(&wc) != 0, "RegisterClassA", GetLastError());
    HWND h = CreateWindowExA(0, "WbTestAnsi", "ansi", WS_OVERLAPPED, 0, 0, 50, 50, NULL, NULL, NULL, NULL);
    t_check(h && ansi_create_ok, "CreateWindowExA: the ANSI procedure gets CREATESTRUCTA", 0);
    t_check(!IsWindowUnicode(h) && IsWindowUnicode(g_main), "IsWindowUnicode", 0);
    SetWindowTextW(h, L"from W");
    t_check(ansi_seen[0] == 'f' && ansi_seen[5] == 'W' && !ansi_seen[6], "Unicode WM_SETTEXT reaches an ANSI procedure as ANSI", 0);
    WCHAR wbuf[16];
    char abuf[16];
    t_check(GetWindowTextW(h, wbuf, 16) == 6 && wstreq(wbuf, L"from W"), "GetWindowTextW on an ANSI window", 0);
    SetWindowTextA(g_main, "from A");
    t_check(GetWindowTextA(g_main, abuf, 16) == 6 && abuf[5] == 'A', "GetWindowTextA on a Unicode window", 0);
    DestroyWindow(h);
    t_check(UnregisterClassA("WbTestAnsi", NULL), "UnregisterClassA", GetLastError());
}

static void misc(void)
{
    WCHAR buf[128];
    char abuf[128];
    int n = wsprintfW(buf, L"%d|%05x|%s|%-3s|%c|%u", -42, 0xBEEF, L"str", L"ab", 'Z', 7u);
    t_check(n == 21 && wstreq(buf, L"-42|0beef|str|ab |Z|7"), "wsprintfW", (unsigned long long)n);
    n = wsprintfA(abuf, "%i-%X-%ls", 5, 255, L"w");
    t_check(n == 6 && abuf[0] == '5' && abuf[2] == 'F' && abuf[5] == 'w', "wsprintfA", (unsigned long long)n);
    RECT a = { 0, 0, 10, 10 }, b = { 5, 5, 20, 20 }, c;
    t_check(IntersectRect(&c, &a, &b) && c.left == 5 && c.right == 10, "IntersectRect", 0);
    t_check(UnionRect(&c, &a, &b) && c.left == 0 && c.right == 20, "UnionRect", 0);
    POINT p = { 3, 3 };
    t_check(PtInRect(&a, p) && OffsetRect(&a, 10, 0) && !PtInRect(&a, p), "PtInRect, OffsetRect", 0);
    t_check(GetSystemMetrics(SM_CXSCREEN) > 0, "GetSystemMetrics", 0);
    t_check(RegisterWindowMessageW(L"WbMsg") == RegisterWindowMessageW(L"wbmsg") && RegisterWindowMessageW(L"WbMsg") >= 0xC000,
            "RegisterWindowMessage", 0);
}

static void destruction(void)
{
    HWND h = g_main, c = GetWindow(h, GW_CHILD);
    log_reset();
    t_check(DestroyWindow(h), "DestroyWindow", GetLastError());
    logging = 0;
    t_check(!IsWindow(h) && !IsWindow(c), "parent and child are gone", 0);
    t_check(child_destroyed && parent_destroy_first, "WM_DESTROY: parent first, then the child", 0);
    t_check(nlog >= 2 && log_msgs[nlog - 1] == WM_NCDESTROY, "WM_NCDESTROY comes last", nlog ? log_msgs[nlog - 1] : 0);
    t_check(!SendMessageW(h, WM_USER + 3, 1, 0) && GetLastError() == ERROR_INVALID_WINDOW_HANDLE, "a destroyed window is invalid", GetLastError());
    t_check(UnregisterClassW(L"WbTestMain", NULL) && UnregisterClassW(L"WbTestChild", NULL), "UnregisterClassW", GetLastError());
}

void start(void)
{
    classes_and_windows();
    messages();
    timers();
    painting();
    gdi();
    ansi();
    misc();
    destruction();
    t_out(t_failures ? "gui_basic: FAILED\n" : "gui_basic: all passed\n");
    ExitProcess(t_failures ? 1 : 0);
}
