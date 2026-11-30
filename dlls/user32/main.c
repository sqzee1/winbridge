/* main.c - user32: runtime helpers, window classes, window creation and
 * destruction, window data, position and visibility.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "user32.h"

/* ---------------- crt, heap, errors ---------------- */

void *memcpy(void *d, const void *s, size_t n) { uint8_t *p = d; const uint8_t *q = s; while (n--) *p++ = *q++; return d; }
void *memset(void *d, int c, size_t n) { uint8_t *p = d; while (n--) *p++ = (uint8_t)c; return d; }
void *memmove(void *d, const void *s, size_t n)
{
    uint8_t *p = d;
    const uint8_t *q = s;
    if (p < q) while (n--) *p++ = *q++;
    else { p += n; q += n; while (n--) *--p = *--q; }
    return d;
}

static HANDLE heap(void)
{
    uint8_t *teb;
    __asm__ volatile("mov %%gs:0x30, %0" : "=r"(teb));
    return *(HANDLE *)(*(uint8_t **)(teb + 0x60) + PEB_PROCESS_HEAP_OFF);
}
void *u_malloc(size_t n) { return RtlAllocateHeap(heap(), HEAP_ZERO_MEMORY, n ? n : 1); }
void  u_free(void *p)    { if (p) RtlFreeHeap(heap(), 0, p); }

void set_error(DWORD e) { RtlSetLastWin32Error(e); }

void set_nt_error(NTSTATUS st)
{
    switch ((uint32_t)st) {
    case 0xC0000008: set_error(ERROR_INVALID_WINDOW_HANDLE); break;   /* STATUS_INVALID_HANDLE */
    case 0xC0000034: set_error(ERROR_CLASS_DOES_NOT_EXIST); break;    /* class lookups */
    case 0xC0000035: set_error(ERROR_CLASS_ALREADY_EXISTS); break;    /* STATUS_OBJECT_NAME_COLLISION */
    case 0xC0000022: set_error(ERROR_CLASS_HAS_WINDOWS); break;       /* STATUS_ACCESS_DENIED (UnregisterClass) */
    default:         set_error(RtlNtStatusToDosError(st));
    }
}

int wstrlen(const WCHAR *s) { int n = 0; if (s) while (s[n]) n++; return n; }

WCHAR *a_to_w(LPCSTR s)
{
    if (!s || IS_INTRESOURCE(s)) return (WCHAR *)s;
    int n = MultiByteToWideChar(0, 0, s, -1, NULL, 0);
    WCHAR *w = u_malloc((size_t)(n > 0 ? n : 1) * sizeof(WCHAR));
    if (w && n > 0) MultiByteToWideChar(0, 0, s, -1, w, n);
    return w;
}

void free_conv(const void *converted, const void *orig)
{
    if (converted && converted != orig && !IS_INTRESOURCE(converted)) u_free((void *)converted);
}

/* ---------------- process-side window/class bookkeeping ---------------- */

static wininfo wins[MAX_WINDOWS];
static uint8_t cls_ansi[MAX_CLASSES];

wininfo *win_info(HWND hwnd)
{
    uintptr_t v = (uintptr_t)hwnd;
    if (v <= WB_HWND_DESKTOP || ((v - WB_HWND_DESKTOP) & 3)) return NULL;
    uintptr_t i = (v - WB_HWND_DESKTOP) / 4;
    return i < MAX_WINDOWS ? &wins[i] : NULL;
}

int win_valid(HWND hwnd)
{
    uint64_t v;
    return hwnd && NT_SUCCESS(NtUserGetWindowLong(hwnd, GWL_STYLE, &v));
}

int class_is_ansi(ATOM a) { return a >= CLASS_ATOM_BASE && a < CLASS_ATOM_BASE + MAX_CLASSES && cls_ansi[a - CLASS_ATOM_BASE]; }
void class_set_ansi(ATOM a, int ansi) { if (a >= CLASS_ATOM_BASE && a < CLASS_ATOM_BASE + MAX_CLASSES) cls_ansi[a - CLASS_ATOM_BASE] = (uint8_t)ansi; }

int __stdcall DllMainCRTStartup(void *module, DWORD reason, void *reserved)
{
    (void)module; (void)reason; (void)reserved;
    return 1;
}

/* ---------------- classes ---------------- */

USER ATOM RegisterClassExW(const WNDCLASSEXW *wc)
{
    ULONG atom = 0;
    if (!wc) { set_error(ERROR_INVALID_PARAMETER); return 0; }
    NTSTATUS st = NtUserRegisterClassEx((PVOID)wc, &atom);
    if (!NT_SUCCESS(st)) { set_nt_error(st); return 0; }
    class_set_ansi((ATOM)atom, 0);
    return (ATOM)atom;
}

USER ATOM RegisterClassExA(const WNDCLASSEXA *wc)
{
    if (!wc || wc->cbSize != sizeof *wc) { set_error(ERROR_INVALID_PARAMETER); return 0; }
    WNDCLASSEXW w;
    memcpy(&w, wc, sizeof w);                        /* same layout, string pointers differ */
    w.lpszClassName = a_to_w(wc->lpszClassName);
    w.lpszMenuName = (LPCWSTR)wc->lpszMenuName;      /* menus are 7b: kept as given */
    ULONG atom = 0;
    NTSTATUS st = NtUserRegisterClassEx(&w, &atom);
    free_conv(w.lpszClassName, wc->lpszClassName);
    if (!NT_SUCCESS(st)) { set_nt_error(st); return 0; }
    class_set_ansi((ATOM)atom, 1);
    return (ATOM)atom;
}

USER ATOM RegisterClassW(const WNDCLASSW *wc)
{
    if (!wc) { set_error(ERROR_INVALID_PARAMETER); return 0; }
    WNDCLASSEXW w = { sizeof w, wc->style, wc->lpfnWndProc, wc->cbClsExtra, wc->cbWndExtra, wc->hInstance,
                      wc->hIcon, wc->hCursor, wc->hbrBackground, wc->lpszMenuName, wc->lpszClassName, NULL };
    return RegisterClassExW(&w);
}

USER ATOM RegisterClassA(const WNDCLASSA *wc)
{
    if (!wc) { set_error(ERROR_INVALID_PARAMETER); return 0; }
    WNDCLASSEXA a = { sizeof a, wc->style, wc->lpfnWndProc, wc->cbClsExtra, wc->cbWndExtra, wc->hInstance,
                      wc->hIcon, wc->hCursor, wc->hbrBackground, wc->lpszMenuName, wc->lpszClassName, NULL };
    return RegisterClassExA(&a);
}

USER BOOL UnregisterClassW(LPCWSTR name, HINSTANCE inst)
{
    NTSTATUS st = NtUserUnregisterClass((PVOID)name, inst);
    if (!NT_SUCCESS(st)) { set_nt_error(st); return FALSE; }
    return TRUE;
}

USER BOOL UnregisterClassA(LPCSTR name, HINSTANCE inst)
{
    WCHAR *w = a_to_w(name);
    BOOL r = UnregisterClassW(w, inst);
    free_conv(w, name);
    return r;
}

USER BOOL GetClassInfoExW(HINSTANCE inst, LPCWSTR name, WNDCLASSEXW *wc)
{
    if (!wc) { set_error(ERROR_INVALID_PARAMETER); return FALSE; }
    NTSTATUS st = NtUserGetClassInfoEx(inst, (PVOID)name, wc);
    if (!NT_SUCCESS(st)) { set_nt_error(st); return FALSE; }
    return TRUE;
}

USER BOOL GetClassInfoExA(HINSTANCE inst, LPCSTR name, WNDCLASSEXA *wc)
{
    if (!wc) { set_error(ERROR_INVALID_PARAMETER); return FALSE; }
    WCHAR *w = a_to_w(name);
    WNDCLASSEXW x;
    x.cbSize = sizeof x;
    BOOL r = GetClassInfoExW(inst, w, &x);
    free_conv(w, name);
    if (!r) return FALSE;
    UINT size = wc->cbSize;
    memcpy(wc, &x, sizeof *wc);
    wc->cbSize = size;
    wc->lpszClassName = name;                         /* the caller's string, as Windows does */
    wc->lpszMenuName = (LPCSTR)x.lpszMenuName;
    return TRUE;
}

USER BOOL GetClassInfoW(HINSTANCE inst, LPCWSTR name, WNDCLASSW *wc)
{
    WNDCLASSEXW x;
    x.cbSize = sizeof x;
    if (!wc || !GetClassInfoExW(inst, name, &x)) return FALSE;
    wc->style = x.style; wc->lpfnWndProc = x.lpfnWndProc; wc->cbClsExtra = x.cbClsExtra; wc->cbWndExtra = x.cbWndExtra;
    wc->hInstance = x.hInstance; wc->hIcon = x.hIcon; wc->hCursor = x.hCursor; wc->hbrBackground = x.hbrBackground;
    wc->lpszMenuName = x.lpszMenuName; wc->lpszClassName = name;
    return TRUE;
}

USER BOOL GetClassInfoA(HINSTANCE inst, LPCSTR name, WNDCLASSA *wc)
{
    WNDCLASSEXA x;
    x.cbSize = sizeof x;
    if (!wc || !GetClassInfoExA(inst, name, &x)) return FALSE;
    wc->style = x.style; wc->lpfnWndProc = x.lpfnWndProc; wc->cbClsExtra = x.cbClsExtra; wc->cbWndExtra = x.cbWndExtra;
    wc->hInstance = x.hInstance; wc->hIcon = x.hIcon; wc->hCursor = x.hCursor; wc->hbrBackground = x.hbrBackground;
    wc->lpszMenuName = x.lpszMenuName; wc->lpszClassName = name;
    return TRUE;
}

USER ULONG_PTR GetClassLongPtrW(HWND hwnd, int index)
{
    uint64_t v = 0;
    NTSTATUS st = NtUserGetWindowLong(hwnd, GWLP_CLASS_BASE + index, &v);
    if (!NT_SUCCESS(st)) { set_nt_error(st); return 0; }
    return v;
}
USER ULONG_PTR GetClassLongPtrA(HWND hwnd, int index) { return GetClassLongPtrW(hwnd, index); }
USER DWORD GetClassLongW(HWND hwnd, int index) { return (DWORD)GetClassLongPtrW(hwnd, index); }
USER DWORD GetClassLongA(HWND hwnd, int index) { return (DWORD)GetClassLongPtrW(hwnd, index); }
USER WORD GetClassWord(HWND hwnd, int index) { return (WORD)GetClassLongPtrW(hwnd, index); }

USER ULONG_PTR SetClassLongPtrW(HWND hwnd, int index, LONG_PTR value)
{
    uint64_t old = 0;
    NTSTATUS st = NtUserSetWindowLong(hwnd, GWLP_CLASS_BASE + index, (ULONG_PTR)value, &old);
    if (!NT_SUCCESS(st)) { set_nt_error(st); return 0; }
    return old;
}
USER ULONG_PTR SetClassLongPtrA(HWND hwnd, int index, LONG_PTR value) { return SetClassLongPtrW(hwnd, index, value); }
USER DWORD SetClassLongW(HWND hwnd, int index, LONG value) { return (DWORD)SetClassLongPtrW(hwnd, index, value); }
USER DWORD SetClassLongA(HWND hwnd, int index, LONG value) { return (DWORD)SetClassLongPtrW(hwnd, index, value); }

USER int GetClassNameW(HWND hwnd, LPWSTR buf, int cap)
{
    if (!buf || cap <= 0) return 0;
    ATOM atom = (ATOM)GetClassLongPtrW(hwnd, GCW_ATOM);
    WNDCLASSEXW x;
    x.cbSize = sizeof x;
    if (!atom || !NT_SUCCESS(NtUserGetClassInfoEx(NULL, (PVOID)(uintptr_t)atom, &x))) { buf[0] = 0; return 0; }
    int n = wstrlen(x.lpszClassName);                /* host memory, same address space */
    if (n > cap - 1) n = cap - 1;
    memcpy(buf, x.lpszClassName, (size_t)n * sizeof(WCHAR));
    buf[n] = 0;
    return n;
}

USER int GetClassNameA(HWND hwnd, LPSTR buf, int cap)
{
    WCHAR w[257];
    if (!buf || cap <= 0) return 0;
    if (!GetClassNameW(hwnd, w, 257)) { buf[0] = 0; return 0; }
    int n = WideCharToMultiByte(0, 0, w, -1, buf, cap, NULL, NULL);
    if (n <= 0) { buf[cap - 1] = 0; return wstrlen(w) < cap ? wstrlen(w) : cap - 1; }
    return n - 1;
}

/* ---------------- window creation and destruction ---------------- */

static HWND create_window(CREATESTRUCTW *cs, int ansi_call, const CREATESTRUCTA *csa)
{
    (void)csa;
    LONG style = cs->style;
    cs->style &= ~(LONG)WS_VISIBLE;                  /* visibility is ShowWindow's business */
    HANDLE h = NULL;
    void *proc = NULL;
    NTSTATUS st = NtUserCreateWindowEx(cs, &h, &proc);
    cs->style = style;
    if (!NT_SUCCESS(st)) {
        if (st == (NTSTATUS)0xC0000008 && (style & WS_CHILD)) set_error(ERROR_TLW_WITH_WSCHILD);
        else set_nt_error(st);
        return NULL;
    }
    HWND hwnd = h;
    wininfo *wi = win_info(hwnd);
    if (wi) {
        memset(wi, 0, sizeof *wi);
        wi->hwnd = (uint32_t)(uintptr_t)hwnd;
        wi->parent = (style & WS_CHILD) ? (uint32_t)(uintptr_t)cs->hwndParent : 0;
        wi->ansi = (uint8_t)class_is_ansi((ATOM)GetClassLongPtrW(hwnd, GCW_ATOM));
    }
    (void)ansi_call;

    MINMAXINFO mmi;
    memset(&mmi, 0, sizeof mmi);
    mmi.ptMaxSize.x = mmi.ptMaxTrackSize.x = 1 << 15;
    mmi.ptMaxSize.y = mmi.ptMaxTrackSize.y = 1 << 15;
    send_w(hwnd, WM_GETMINMAXINFO, 0, (LPARAM)&mmi);

    if (!send_w(hwnd, WM_NCCREATE, 0, (LPARAM)cs)) { DestroyWindow(hwnd); set_error(ERROR_NOT_FOUND); return NULL; }
    RECT rc = { 0, 0, cs->cx, cs->cy };
    send_w(hwnd, WM_NCCALCSIZE, 0, (LPARAM)&rc);
    if (send_w(hwnd, WM_CREATE, 0, (LPARAM)cs) == -1) { DestroyWindow(hwnd); return NULL; }
    if (!win_valid(hwnd)) return NULL;               /* destroyed itself during WM_CREATE */
    send_w(hwnd, WM_SIZE, SIZE_RESTORED, MAKELPARAM(cs->cx, cs->cy));
    send_w(hwnd, WM_MOVE, 0, MAKELPARAM(cs->x, cs->y));
    if (style & WS_VISIBLE) ShowWindow(hwnd, SW_SHOW);
    return hwnd;
}

USER HWND CreateWindowExW(DWORD exstyle, LPCWSTR cls, LPCWSTR name, DWORD style, int x, int y, int cx, int cy,
                          HWND parent, HMENU menu, HINSTANCE inst, LPVOID param)
{
    if ((uintptr_t)parent == WB_HWND_DESKTOP) parent = NULL;
    CREATESTRUCTW cs = { param, inst, menu, parent, cy, cx, y, x, (LONG)style, name, cls, exstyle };
    return create_window(&cs, 0, NULL);
}

USER HWND CreateWindowExA(DWORD exstyle, LPCSTR cls, LPCSTR name, DWORD style, int x, int y, int cx, int cy,
                          HWND parent, HMENU menu, HINSTANCE inst, LPVOID param)
{
    if ((uintptr_t)parent == WB_HWND_DESKTOP) parent = NULL;
    WCHAR *wcls = a_to_w(cls), *wname = a_to_w(name);
    CREATESTRUCTW cs = { param, inst, menu, parent, cy, cx, y, x, (LONG)style, wname, wcls, exstyle };
    CREATESTRUCTA csa = { param, inst, menu, parent, cy, cx, y, x, (LONG)style, name, cls, exstyle };
    HWND h = create_window(&cs, 1, &csa);
    free_conv(wcls, cls);
    free_conv(wname, name);
    return h;
}

static void destroy_tree(HWND hwnd)
{
    wininfo *wi = win_info(hwnd);
    if (wi) wi->destroying = 1;
    send_w(hwnd, WM_DESTROY, 0, 0);
    /* children (and owned windows) after the parent's WM_DESTROY, as Windows does */
    uint32_t h = (uint32_t)(uintptr_t)hwnd;
    for (int i = 1; i < MAX_WINDOWS; i++) {
        wininfo *c = win_info(hwnd_of(WB_HWND_DESKTOP + (uint64_t)i * 4));
        if (!c || !c->hwnd || c->destroying) continue;
        uint64_t owner = 0;
        if (c->parent == h || (NT_SUCCESS(NtUserGetWindowLong(hwnd_of(c->hwnd), GWLP_HWNDPARENT, &owner)) && owner == h))
            destroy_tree(hwnd_of(c->hwnd));
    }
    send_w(hwnd, WM_NCDESTROY, 0, 0);
    NtUserDestroyWindow(hwnd);
    if (wi) memset(wi, 0, sizeof *wi);
}

USER BOOL DestroyWindow(HWND hwnd)
{
    wininfo *wi = win_info(hwnd);
    if (!win_valid(hwnd)) { set_error(ERROR_INVALID_WINDOW_HANDLE); return FALSE; }
    if (wi && wi->destroying) return TRUE;
    if (IsWindowVisible(hwnd)) NtUserShowWindow(hwnd, SW_HIDE, NULL);
    destroy_tree(hwnd);
    return TRUE;
}

USER BOOL IsWindow(HWND hwnd) { return win_valid(hwnd) || (uintptr_t)hwnd == WB_HWND_DESKTOP; }

USER HWND GetDesktopWindow(void) { return hwnd_of(WB_HWND_DESKTOP); }

/* ---------------- window data ---------------- */

USER LONG_PTR GetWindowLongPtrW(HWND hwnd, int index)
{
    uint64_t v = 0;
    NTSTATUS st = NtUserGetWindowLong(hwnd, index, &v);
    if (!NT_SUCCESS(st)) {
        if (st == (NTSTATUS)0xC000000D) set_error(ERROR_INVALID_INDEX); else set_nt_error(st);
        return 0;
    }
    return (LONG_PTR)v;
}
USER LONG_PTR GetWindowLongPtrA(HWND hwnd, int index) { return GetWindowLongPtrW(hwnd, index); }
USER LONG GetWindowLongW(HWND hwnd, int index) { return (LONG)GetWindowLongPtrW(hwnd, index); }
USER LONG GetWindowLongA(HWND hwnd, int index) { return (LONG)GetWindowLongPtrW(hwnd, index); }
USER WORD GetWindowWord(HWND hwnd, int index) { return (WORD)GetWindowLongPtrW(hwnd, index); }

static LONG_PTR set_long(HWND hwnd, int index, LONG_PTR value, int ansi)
{
    uint64_t old = 0;
    if (index == GWL_STYLE) {
        /* visibility goes through ShowWindow; the other bits are stored */
        LONG_PTR cur = GetWindowLongPtrW(hwnd, GWL_STYLE);
        if ((cur ^ value) & WS_VISIBLE) NtUserShowWindow(hwnd, (value & WS_VISIBLE) ? SW_SHOWNA : SW_HIDE, NULL);
    }
    NTSTATUS st = NtUserSetWindowLong(hwnd, index, (ULONG_PTR)value, &old);
    if (!NT_SUCCESS(st)) {
        if (st == (NTSTATUS)0xC000000D) set_error(ERROR_INVALID_INDEX); else set_nt_error(st);
        return 0;
    }
    if (index == GWLP_WNDPROC) {
        wininfo *wi = win_info(hwnd);
        if (wi) wi->ansi = (uint8_t)ansi;
    }
    set_error(0);
    return (LONG_PTR)old;
}
USER LONG_PTR SetWindowLongPtrW(HWND hwnd, int index, LONG_PTR value) { return set_long(hwnd, index, value, 0); }
USER LONG_PTR SetWindowLongPtrA(HWND hwnd, int index, LONG_PTR value) { return set_long(hwnd, index, value, 1); }
USER LONG SetWindowLongW(HWND hwnd, int index, LONG value) { return (LONG)set_long(hwnd, index, value, 0); }
USER LONG SetWindowLongA(HWND hwnd, int index, LONG value) { return (LONG)set_long(hwnd, index, value, 1); }
USER WORD SetWindowWord(HWND hwnd, int index, WORD value) { return (WORD)set_long(hwnd, index, value, 0); }

USER int GetDlgCtrlID(HWND hwnd) { return (int)GetWindowLongPtrW(hwnd, GWLP_ID); }

USER BOOL IsWindowUnicode(HWND hwnd)
{
    wininfo *wi = win_info(hwnd);
    return wi && win_valid(hwnd) && !wi->ansi;
}

USER DWORD GetWindowThreadProcessId(HWND hwnd, LPDWORD pid)
{
    ULONG tid = 0, p = 0;
    NTSTATUS st = NtUserGetWindowThread(hwnd, &tid, &p);
    if (!NT_SUCCESS(st)) { set_nt_error(st); return 0; }
    if (pid) *pid = p;
    return tid;
}

/* ---------------- text ---------------- */

USER BOOL SetWindowTextW(HWND hwnd, LPCWSTR text) { return (BOOL)SendMessageW(hwnd, WM_SETTEXT, 0, (LPARAM)text); }

USER BOOL SetWindowTextA(HWND hwnd, LPCSTR text)
{
    WCHAR *w = a_to_w(text);
    BOOL r = (BOOL)SendMessageW(hwnd, WM_SETTEXT, 0, (LPARAM)w);
    free_conv(w, text);
    return r;
}

USER int GetWindowTextW(HWND hwnd, LPWSTR buf, int cap)
{
    if (!buf || cap <= 0) return 0;
    buf[0] = 0;
    return (int)SendMessageW(hwnd, WM_GETTEXT, (WPARAM)cap, (LPARAM)buf);
}

USER int GetWindowTextA(HWND hwnd, LPSTR buf, int cap)
{
    if (!buf || cap <= 0) return 0;
    buf[0] = 0;
    WCHAR *w = u_malloc((size_t)cap * sizeof(WCHAR));
    if (!w) return 0;
    SendMessageW(hwnd, WM_GETTEXT, (WPARAM)cap, (LPARAM)w);
    int n = WideCharToMultiByte(0, 0, w, -1, buf, cap, NULL, NULL);
    u_free(w);
    if (n <= 0) { buf[cap - 1] = 0; n = 1; }
    return n - 1;
}

USER int GetWindowTextLengthW(HWND hwnd) { return (int)SendMessageW(hwnd, WM_GETTEXTLENGTH, 0, 0); }
USER int GetWindowTextLengthA(HWND hwnd) { return (int)SendMessageW(hwnd, WM_GETTEXTLENGTH, 0, 0) * 2; }  /* upper bound, allowed */

/* ---------------- position, size, visibility ---------------- */

USER BOOL GetWindowRect(HWND hwnd, RECT *r)
{
    if (!r) { set_error(ERROR_INVALID_PARAMETER); return FALSE; }
    NTSTATUS st = NtUserGetWindowRect(hwnd, WB_RECT_WINDOW, r);
    if (!NT_SUCCESS(st)) { set_nt_error(st); return FALSE; }
    return TRUE;
}

USER BOOL GetClientRect(HWND hwnd, RECT *r)
{
    if (!r) { set_error(ERROR_INVALID_PARAMETER); return FALSE; }
    NTSTATUS st = NtUserGetWindowRect(hwnd, WB_RECT_CLIENT, r);
    if (!NT_SUCCESS(st)) { set_nt_error(st); return FALSE; }
    return TRUE;
}

/* 7a: no non-client area (the compositor draws the frame), so the client origin is the window origin */
static int client_origin(HWND hwnd, POINT *o)
{
    RECT r = { 0, 0, 0, 0 };
    if (hwnd && (uintptr_t)hwnd != WB_HWND_DESKTOP && !GetWindowRect(hwnd, &r)) return 0;
    o->x = r.left;
    o->y = r.top;
    return 1;
}

USER BOOL ClientToScreen(HWND hwnd, POINT *p)
{
    POINT o;
    if (!p || !client_origin(hwnd, &o)) return FALSE;
    p->x += o.x; p->y += o.y;
    return TRUE;
}

USER BOOL ScreenToClient(HWND hwnd, POINT *p)
{
    POINT o;
    if (!p || !client_origin(hwnd, &o)) return FALSE;
    p->x -= o.x; p->y -= o.y;
    return TRUE;
}

USER int MapWindowPoints(HWND from, HWND to, POINT *pts, UINT n)
{
    POINT a = { 0, 0 }, b = { 0, 0 };
    if (!client_origin(from, &a) || !client_origin(to, &b)) return 0;
    LONG dx = a.x - b.x, dy = a.y - b.y;
    for (UINT i = 0; i < n; i++) { pts[i].x += dx; pts[i].y += dy; }
    return MAKELONG((WORD)dx, (WORD)dy);
}

USER BOOL AdjustWindowRectEx(RECT *r, DWORD style, BOOL menu, DWORD exstyle)
{
    /* window rect == client rect while the compositor draws the frame (7a) */
    (void)style; (void)menu; (void)exstyle;
    return r != NULL;
}
USER BOOL AdjustWindowRect(RECT *r, DWORD style, BOOL menu) { return AdjustWindowRectEx(r, style, menu, 0); }
USER BOOL AdjustWindowRectExForDpi(RECT *r, DWORD style, BOOL menu, DWORD exstyle, UINT dpi) { (void)dpi; return AdjustWindowRectEx(r, style, menu, exstyle); }

USER BOOL SetWindowPos(HWND hwnd, HWND after, int x, int y, int cx, int cy, UINT flags)
{
    if (!win_valid(hwnd)) { set_error(ERROR_INVALID_WINDOW_HANDLE); return FALSE; }
    RECT old;
    GetWindowRect(hwnd, &old);
    HWND parent = GetParent(hwnd);
    if (parent && (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_CHILD)) {   /* children: parent client coordinates */
        POINT o = { old.left, old.top };
        ScreenToClient(parent, &o);
        old.right += o.x - old.left; old.bottom += o.y - old.top; old.left = o.x; old.top = o.y;
    }
    WINDOWPOS wp = { hwnd, after, x, y, cx, cy, flags };
    if (flags & SWP_NOMOVE) { wp.x = old.left; wp.y = old.top; }
    if (flags & SWP_NOSIZE) { wp.cx = old.right - old.left; wp.cy = old.bottom - old.top; }
    if ((flags & (SWP_NOMOVE | SWP_NOSIZE)) != (SWP_NOMOVE | SWP_NOSIZE))
        send_w(hwnd, WM_WINDOWPOSCHANGING, 0, (LPARAM)&wp);
    ULONG changed = 0;
    NTSTATUS st = NtUserSetWindowPos(hwnd, wp.hwndInsertAfter, wp.x, wp.y, wp.cx, wp.cy, wp.flags & (SWP_NOMOVE | SWP_NOSIZE), &changed);
    if (!NT_SUCCESS(st)) { set_nt_error(st); return FALSE; }
    if (flags & SWP_SHOWWINDOW) ShowWindow(hwnd, (flags & SWP_NOACTIVATE) ? SW_SHOWNA : SW_SHOW);
    if (flags & SWP_HIDEWINDOW) ShowWindow(hwnd, SW_HIDE);
    if (changed || (flags & SWP_FRAMECHANGED)) {
        if (!(changed & 1)) wp.flags |= SWP_NOMOVE;
        if (!(changed & 2)) wp.flags |= SWP_NOSIZE;
        send_w(hwnd, WM_WINDOWPOSCHANGED, 0, (LPARAM)&wp);
    }
    return TRUE;
}

USER BOOL MoveWindow(HWND hwnd, int x, int y, int cx, int cy, BOOL repaint)
{
    UINT f = SWP_NOZORDER | SWP_NOACTIVATE | (repaint ? 0 : SWP_NOREDRAW);
    return SetWindowPos(hwnd, NULL, x, y, cx, cy, f);
}

USER BOOL ShowWindow(HWND hwnd, int cmd)
{
    if (!win_valid(hwnd)) { set_error(ERROR_INVALID_WINDOW_HANDLE); return FALSE; }
    int show = cmd != SW_HIDE;
    int was = (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_VISIBLE) != 0;
    if (show != was) send_w(hwnd, WM_SHOWWINDOW, (WPARAM)show, 0);
    ULONG wv = 0;
    NTSTATUS st = NtUserShowWindow(hwnd, show ? SW_SHOW : SW_HIDE, &wv);
    if (!NT_SUCCESS(st)) { set_nt_error(st); return FALSE; }
    if (show && !was && !(GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_CHILD) &&
        cmd != SW_SHOWNA && cmd != SW_SHOWNOACTIVATE && cmd != SW_SHOWMINNOACTIVE) {
        HANDLE old = NULL;
        NtUserSetThreadState(WB_TS_ACTIVE, hwnd, &old);
        if (old != hwnd) {
            if (old && win_valid(old)) send_w(old, WM_ACTIVATE, WA_INACTIVE, (LPARAM)hwnd);
            send_w(hwnd, WM_ACTIVATE, WA_ACTIVE, (LPARAM)old);
            HANDLE f = NULL;
            NtUserGetThreadState(WB_TS_FOCUS, &f);
            if (!f || !win_valid(f)) { HANDLE of; NtUserSetThreadState(WB_TS_FOCUS, hwnd, &of); }
        }
    }
    return was;
}

USER BOOL ShowWindowAsync(HWND hwnd, int cmd) { return ShowWindow(hwnd, cmd); }

USER BOOL IsWindowVisible(HWND hwnd)
{
    for (int depth = 0; hwnd && depth < 64; depth++) {
        uint64_t style;
        if (!NT_SUCCESS(NtUserGetWindowLong(hwnd, GWL_STYLE, &style)) || !(style & WS_VISIBLE)) return FALSE;
        if (!(style & WS_CHILD)) return TRUE;
        uint64_t p;
        if (!NT_SUCCESS(NtUserGetWindowLong(hwnd, GWLP_HWNDPARENT, &p))) return FALSE;
        hwnd = hwnd_of(p);
    }
    return FALSE;
}

USER BOOL IsIconic(HWND hwnd) { return (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_MINIMIZE) != 0; }
USER BOOL IsZoomed(HWND hwnd) { return (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_MAXIMIZE) != 0; }

USER BOOL IsWindowEnabled(HWND hwnd) { return win_valid(hwnd) && !(GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_DISABLED); }

USER BOOL EnableWindow(HWND hwnd, BOOL enable)
{
    uint64_t style;
    if (!NT_SUCCESS(NtUserGetWindowLong(hwnd, GWL_STYLE, &style))) { set_error(ERROR_INVALID_WINDOW_HANDLE); return FALSE; }
    BOOL was_disabled = (style & WS_DISABLED) != 0;
    if (enable == was_disabled) {
        uint64_t ns = enable ? (style & ~(uint64_t)WS_DISABLED) : (style | WS_DISABLED);
        NtUserSetWindowLong(hwnd, GWL_STYLE, ns & ~(uint64_t)WS_VISIBLE, NULL);
        if (!enable) {
            HANDLE f = NULL;
            NtUserGetThreadState(WB_TS_FOCUS, &f);
            if (f == hwnd) NtUserSetThreadState(WB_TS_FOCUS, NULL, &f);
        }
        send_w(hwnd, WM_ENABLE, (WPARAM)enable, 0);
    }
    return was_disabled;
}

/* ---------------- relationships ---------------- */

USER HWND GetParent(HWND hwnd)
{
    uint64_t style, p;
    if (!NT_SUCCESS(NtUserGetWindowLong(hwnd, GWL_STYLE, &style))) { set_error(ERROR_INVALID_WINDOW_HANDLE); return NULL; }
    if (!(style & (WS_CHILD | WS_POPUP))) return NULL;
    if (!NT_SUCCESS(NtUserGetWindowLong(hwnd, GWLP_HWNDPARENT, &p))) return NULL;
    return hwnd_of(p);
}

USER HWND SetParent(HWND hwnd, HWND parent)
{
    (void)parent;
    HWND old = GetParent(hwnd);
    set_error(ERROR_INVALID_PARAMETER);                  /* reparenting arrives with 7b */
    (void)old;
    return NULL;
}

USER HWND GetAncestor(HWND hwnd, UINT flags)
{
    if (!win_valid(hwnd)) return NULL;
    if (flags == GA_PARENT) {
        uint64_t style = (uint64_t)GetWindowLongPtrW(hwnd, GWL_STYLE);
        return (style & WS_CHILD) ? hwnd_of((uint64_t)GetWindowLongPtrW(hwnd, GWLP_HWNDPARENT)) : GetDesktopWindow();
    }
    for (int depth = 0; depth < 64; depth++) {
        uint64_t style = (uint64_t)GetWindowLongPtrW(hwnd, GWL_STYLE);
        if (!(style & WS_CHILD)) break;
        hwnd = hwnd_of((uint64_t)GetWindowLongPtrW(hwnd, GWLP_HWNDPARENT));
    }
    if (flags == GA_ROOTOWNER) {
        for (int depth = 0; depth < 64; depth++) {
            HWND o = hwnd_of((uint64_t)GetWindowLongPtrW(hwnd, GWLP_HWNDPARENT));
            if (!o) break;
            hwnd = o;
        }
    }
    return hwnd;
}

USER BOOL IsChild(HWND parent, HWND hwnd)
{
    for (int depth = 0; hwnd && depth < 64; depth++) {
        uint64_t style = (uint64_t)GetWindowLongPtrW(hwnd, GWL_STYLE);
        if (!(style & WS_CHILD)) return FALSE;
        hwnd = hwnd_of((uint64_t)GetWindowLongPtrW(hwnd, GWLP_HWNDPARENT));
        if (hwnd == parent) return TRUE;
    }
    return FALSE;
}

/* sibling order = creation order (no z-order of our own before 7b) */
static HWND scan(uint32_t parent, int from, int step)
{
    for (int i = from; i >= 1 && i < MAX_WINDOWS; i += step) {
        wininfo *c = win_info(hwnd_of(WB_HWND_DESKTOP + (uint64_t)i * 4));
        if (c && c->hwnd && c->parent == parent && win_valid(hwnd_of(c->hwnd))) return hwnd_of(c->hwnd);
    }
    return NULL;
}

USER HWND GetWindow(HWND hwnd, UINT cmd)
{
    wininfo *wi = win_info(hwnd);
    if (!wi || !win_valid(hwnd)) { set_error(ERROR_INVALID_WINDOW_HANDLE); return NULL; }
    int idx = (int)(((uintptr_t)hwnd - WB_HWND_DESKTOP) / 4);
    switch (cmd) {
    case GW_CHILD:    return scan((uint32_t)(uintptr_t)hwnd, 1, 1);
    case GW_HWNDFIRST: return scan(wi->parent, 1, 1);
    case GW_HWNDLAST: return scan(wi->parent, MAX_WINDOWS - 1, -1);
    case GW_HWNDNEXT: return scan(wi->parent, idx + 1, 1);
    case GW_HWNDPREV: return scan(wi->parent, idx - 1, -1);
    case GW_OWNER:    return wi->parent ? NULL : hwnd_of((uint64_t)GetWindowLongPtrW(hwnd, GWLP_HWNDPARENT));
    }
    set_error(ERROR_INVALID_PARAMETER);
    return NULL;
}

USER HWND GetTopWindow(HWND hwnd) { return hwnd ? GetWindow(hwnd, GW_CHILD) : scan(0, 1, 1); }

typedef BOOL (*WNDENUMPROC)(HWND, LPARAM);

USER BOOL EnumChildWindows(HWND parent, WNDENUMPROC proc, LPARAM lp)
{
    for (int i = 1; i < MAX_WINDOWS; i++) {
        HWND h = hwnd_of(WB_HWND_DESKTOP + (uint64_t)i * 4);
        wininfo *c = win_info(h);
        if (!c || !c->hwnd || !c->parent || !IsChild(parent, h)) continue;
        if (!proc(h, lp)) return FALSE;
    }
    return TRUE;
}

USER BOOL EnumWindows(WNDENUMPROC proc, LPARAM lp)
{
    for (int i = 1; i < MAX_WINDOWS; i++) {
        HWND h = hwnd_of(WB_HWND_DESKTOP + (uint64_t)i * 4);
        wininfo *c = win_info(h);
        if (!c || !c->hwnd || c->parent || !win_valid(h)) continue;
        if (!proc(h, lp)) return FALSE;
    }
    return TRUE;
}

USER BOOL EnumThreadWindows(DWORD tid, WNDENUMPROC proc, LPARAM lp)
{
    for (int i = 1; i < MAX_WINDOWS; i++) {
        HWND h = hwnd_of(WB_HWND_DESKTOP + (uint64_t)i * 4);
        wininfo *c = win_info(h);
        if (!c || !c->hwnd || c->parent || GetWindowThreadProcessId(h, NULL) != tid) continue;
        if (!proc(h, lp)) return FALSE;
    }
    return TRUE;
}

static int name_eq(LPCWSTR a, LPCWSTR b)
{
    for (;; a++, b++) {
        WCHAR x = *a, y = *b;
        if (x >= 'a' && x <= 'z') x -= 32;
        if (y >= 'a' && y <= 'z') y -= 32;
        if (x != y) return 0;
        if (!x) return 1;
    }
}

USER HWND FindWindowExW(HWND parent, HWND after, LPCWSTR cls, LPCWSTR title)
{
    uint32_t p = (parent && (uintptr_t)parent != WB_HWND_DESKTOP) ? (uint32_t)(uintptr_t)parent : 0;
    int start = after ? (int)(((uintptr_t)after - WB_HWND_DESKTOP) / 4) + 1 : 1;
    for (int i = start; i < MAX_WINDOWS; i++) {
        HWND h = hwnd_of(WB_HWND_DESKTOP + (uint64_t)i * 4);
        wininfo *c = win_info(h);
        if (!c || !c->hwnd || c->parent != p || !win_valid(h)) continue;
        if (cls) {
            if (IS_INTRESOURCE(cls)) { if ((ATOM)GetClassLongPtrW(h, GCW_ATOM) != (ATOM)(uintptr_t)cls) continue; }
            else { WCHAR n[257]; GetClassNameW(h, n, 257); if (!name_eq(n, cls)) continue; }
        }
        if (title) {
            WCHAR t[512];
            NtUserGetWindowText(h, t, 512, NULL);
            int k = 0;
            while (t[k] == title[k] && t[k]) k++;
            if (t[k] != title[k]) continue;
        }
        return h;
    }
    set_error(ERROR_NOT_FOUND);
    return NULL;
}

USER HWND FindWindowW(LPCWSTR cls, LPCWSTR title) { return FindWindowExW(NULL, NULL, cls, title); }

USER HWND FindWindowExA(HWND parent, HWND after, LPCSTR cls, LPCSTR title)
{
    WCHAR *c = a_to_w(cls), *t = a_to_w(title);
    HWND h = FindWindowExW(parent, after, c, t);
    free_conv(c, cls);
    free_conv(t, title);
    return h;
}

USER HWND FindWindowA(LPCSTR cls, LPCSTR title) { return FindWindowExA(NULL, NULL, cls, title); }
