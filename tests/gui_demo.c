/* gui_demo.c - phase 7a manual demo: a real window on the Wayland display.
 *   ./build/winbridge build/tests/gui_demo.exe
 * Type to edit the line of text, click to drop squares, resize the window,
 * close it (or press Escape / Alt+F4) to quit. A timer animates a bar.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include <windows.h>

void *memset(void *d, int c, size_t n) { unsigned char *p = d; while (n--) *p++ = (unsigned char)c; return d; }
void *memcpy(void *d, const void *s, size_t n) { unsigned char *p = d; const unsigned char *q = s; while (n--) *p++ = *q++; return d; }

static WCHAR text[256] = L"WinBridge 7a: digite aqui";
static int ntext = 25;
static POINT clicks[64];
static int nclicks;
static int phase;

static LRESULT CALLBACK proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE:
        SetTimer(hwnd, 1, 30, NULL);
        return 0;
    case WM_TIMER:
        phase = (phase + 4) % 400;
        {
            RECT r = { 0, 0, 2000, 12 };
            InvalidateRect(hwnd, &r, FALSE);
        }
        return 0;
    case WM_CHAR:
        if (wp == 8) { if (ntext) ntext--; }
        else if (wp == 27) { DestroyWindow(hwnd); return 0; }
        else if (wp >= 32 && ntext < 255) text[ntext++] = (WCHAR)wp;
        InvalidateRect(hwnd, NULL, TRUE);
        return 0;
    case WM_LBUTTONDOWN:
        if (nclicks < 64) { clicks[nclicks].x = (short)LOWORD(lp); clicks[nclicks].y = (short)HIWORD(lp); nclicks++; }
        InvalidateRect(hwnd, NULL, TRUE);
        return 0;
    case WM_SIZE:
        InvalidateRect(hwnd, NULL, TRUE);
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        RECT bar = { 0, 0, rc.right, 12 };
        FillRect(hdc, &bar, (HBRUSH)(COLOR_BTNFACE + 1));
        HBRUSH blue = CreateSolidBrush(RGB(0, 120, 215));
        RECT mov = { phase * rc.right / 400, 2, phase * rc.right / 400 + 60, 10 };
        FillRect(hdc, &mov, blue);
        HBRUSH red = CreateSolidBrush(RGB(220, 40, 40));
        for (int i = 0; i < nclicks; i++) {
            RECT c = { clicks[i].x - 6, clicks[i].y - 6, clicks[i].x + 6, clicks[i].y + 6 };
            FillRect(hdc, &c, red);
        }
        DeleteObject(red);
        DeleteObject(blue);
        HFONT font = CreateFontW(-22, 0, 0, 0, FW_NORMAL, 0, 0, 0, 0, 0, 0, 0, 0, L"Segoe UI");
        HGDIOBJ old = SelectObject(hdc, font);
        SetBkMode(hdc, TRANSPARENT);
        RECT tr = { 20, 30, rc.right - 20, rc.bottom - 20 };
        DrawTextW(hdc, text, ntext, &tr, DT_LEFT | DT_WORDBREAK);
        SelectObject(hdc, old);
        DeleteObject(font);
        WCHAR info[64];
        wsprintfW(info, L"%d x %d, %d cliques", (int)rc.right, (int)rc.bottom, nclicks);
        TextOutW(hdc, 20, rc.bottom - 24, info, lstrlenW(info));
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_DESTROY:
        KillTimer(hwnd, 1);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void start(void)
{
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = proc;
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = L"WbDemo";
    RegisterClassExW(&wc);
    HWND h = CreateWindowExW(0, L"WbDemo", L"WinBridge - demo 7a", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                             CW_USEDEFAULT, CW_USEDEFAULT, 640, 400, NULL, NULL, NULL, NULL);
    if (!h) ExitProcess(1);
    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    ExitProcess((UINT)m.wParam);
}
