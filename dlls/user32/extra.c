/* extra.c - the user32 corners Qt touches that WinBridge does not model
 * much: keyboard layouts (one, US English), the caret (state only, it is
 * not drawn), touch input (no touch devices), device and power
 * notifications (registered, never sent) and message filters.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "user32.h"

#define US_LAYOUT ((HANDLE)(ULONG_PTR)0x04090409)

/* ---------------- keyboard layout ---------------- */

USER HANDLE GetKeyboardLayout(DWORD tid) { (void)tid; return US_LAYOUT; }

USER int GetKeyboardLayoutList(int n, HANDLE *list)
{
    if (n > 0 && list) list[0] = US_LAYOUT;
    return 1;
}

#define VK_BACK     0x08
#define VK_TAB      0x09
#define VK_RETURN   0x0D
#define VK_SHIFT    0x10
#define VK_CONTROL  0x11
#define VK_CAPITAL  0x14
#define VK_ESCAPE   0x1B
#define VK_SPACE    0x20

/* VK_OEM_* keys of the US layout: vk, plain, shifted */
static const struct { BYTE vk; char plain, shifted; } oem_keys[] = {
    { 0xBA, ';', ':' }, { 0xBB, '=', '+' }, { 0xBC, ',', '<' }, { 0xBD, '-', '_' }, { 0xBE, '.', '>' },
    { 0xBF, '/', '?' }, { 0xC0, '`', '~' }, { 0xDB, '[', '{' }, { 0xDC, '\\', '|' }, { 0xDD, ']', '}' },
    { 0xDE, '\'', '"' }, { 0xE2, '\\', '|' },
};

/* the character a key makes on the US layout, 0 if none */
WCHAR us_char(UINT vk, const BYTE *keys)
{
    int shift = keys && (keys[VK_SHIFT] & 0x80);
    int ctrl = keys && (keys[VK_CONTROL] & 0x80);
    int alt = keys && (keys[VK_MENU] & 0x80);
    int caps = keys && (keys[VK_CAPITAL] & 0x01);
    if (ctrl && alt) return 0;                       /* AltGr: nothing on the US layout */
    if (vk >= 'A' && vk <= 'Z') {
        if (ctrl) return (WCHAR)(vk - 'A' + 1);
        return (WCHAR)((shift ^ caps) ? vk : vk + 32);
    }
    if (ctrl) {
        if (vk == 0xDB) return 0x1B;
        if (vk == 0xDC) return 0x1C;
        if (vk == 0xDD) return 0x1D;
        if (vk == VK_BACK) return 0x7F;
        if (vk == VK_RETURN) return '\n';
        if (vk == VK_SPACE) return ' ';
        return 0;
    }
    if (vk >= '0' && vk <= '9') return shift ? (WCHAR)")!@#$%^&*("[vk - '0'] : (WCHAR)vk;
    if (vk >= 0x60 && vk <= 0x69) return (WCHAR)('0' + vk - 0x60);   /* numpad */
    switch (vk) {
    case VK_SPACE: return ' ';
    case VK_RETURN: return '\r';
    case VK_BACK: return 0x08;
    case VK_TAB: return '\t';
    case VK_ESCAPE: return 0x1B;
    case 0x6A: return '*';
    case 0x6B: return '+';
    case 0x6D: return '-';
    case 0x6E: return '.';
    case 0x6F: return '/';
    }
    for (unsigned i = 0; i < sizeof oem_keys / sizeof oem_keys[0]; i++)
        if (oem_keys[i].vk == vk) return (WCHAR)(shift ? oem_keys[i].shifted : oem_keys[i].plain);
    return 0;
}

USER int ToUnicodeEx(UINT vk, UINT scan, const BYTE *keys, LPWSTR buf, int cap, UINT flags, HANDLE layout)
{
    (void)scan; (void)flags; (void)layout;
    WCHAR c = us_char(vk, keys);
    if (!c) return 0;
    if (buf && cap > 0) {
        buf[0] = c;
        if (cap > 1) buf[1] = 0;
    }
    return 1;
}

USER int ToUnicode(UINT vk, UINT scan, const BYTE *keys, LPWSTR buf, int cap, UINT flags)
{
    return ToUnicodeEx(vk, scan, keys, buf, cap, flags, US_LAYOUT);
}

USER int ToAscii(UINT vk, UINT scan, const BYTE *keys, LPWORD out, UINT flags)
{
    (void)scan; (void)flags;
    WCHAR c = us_char(vk, keys);
    if (!c || c > 0x7F) return 0;
    if (out) *out = c;
    return 1;
}

/* ---------------- caret: kept, not drawn ---------------- */

static struct { HWND hwnd; int w, h, x, y, hidden; } caret;

USER BOOL CreateCaret(HWND hwnd, HANDLE bitmap, int w, int h)
{
    (void)bitmap;
    caret.hwnd = hwnd;
    caret.w = w;
    caret.h = h;
    caret.x = caret.y = 0;
    caret.hidden = 1;                                /* a new caret starts hidden */
    return TRUE;
}

USER BOOL DestroyCaret(void)  { caret.hwnd = NULL; return TRUE; }
USER BOOL HideCaret(HWND hwnd) { (void)hwnd; if (!caret.hwnd) return FALSE; caret.hidden++; return TRUE; }
USER BOOL ShowCaret(HWND hwnd) { (void)hwnd; if (!caret.hwnd) return FALSE; if (caret.hidden) caret.hidden--; return TRUE; }

USER BOOL SetCaretPos(int x, int y)
{
    if (!caret.hwnd) return FALSE;
    caret.x = x;
    caret.y = y;
    return TRUE;
}

USER BOOL GetCaretPos(POINT *p)
{
    if (!p) return FALSE;
    p->x = caret.x;
    p->y = caret.y;
    return TRUE;
}

/* ---------------- touch: there are no touch devices ---------------- */

USER BOOL RegisterTouchWindow(HWND hwnd, ULONG flags)  { (void)flags; return win_valid(hwnd); }
USER BOOL UnregisterTouchWindow(HWND hwnd)             { return win_valid(hwnd); }
USER BOOL IsTouchWindow(HWND hwnd, PULONG flags)        { (void)hwnd; if (flags) *flags = 0; return FALSE; }
USER BOOL CloseTouchInputHandle(HANDLE h)               { (void)h; return TRUE; }

USER BOOL GetTouchInputInfo(HANDLE h, UINT n, LPVOID inputs, int size)
{
    (void)h; (void)n; (void)inputs; (void)size;
    set_error(ERROR_INVALID_HANDLE);
    return FALSE;
}

/* ---------------- notifications: registered, never sent ---------------- */

static LONG next_notify;

static HANDLE new_notify(void)
{
    return (HANDLE)(ULONG_PTR)(0x7E000000u + (ULONG)__atomic_add_fetch(&next_notify, 1, __ATOMIC_RELAXED));
}

USER HANDLE RegisterDeviceNotificationW(HANDLE recipient, LPVOID filter, DWORD flags)
{
    (void)recipient; (void)filter; (void)flags;
    return new_notify();
}

USER HANDLE RegisterDeviceNotificationA(HANDLE recipient, LPVOID filter, DWORD flags)
{
    return RegisterDeviceNotificationW(recipient, filter, flags);
}

USER BOOL UnregisterDeviceNotification(HANDLE h) { return h != NULL; }

USER HANDLE RegisterPowerSettingNotification(HANDLE recipient, const void *guid, DWORD flags)
{
    (void)recipient; (void)guid; (void)flags;
    return new_notify();
}

USER BOOL UnregisterPowerSettingNotification(HANDLE h) { return h != NULL; }

/* ---------------- misc ---------------- */

/* there is no integrity level separation: every message gets through */
USER BOOL ChangeWindowMessageFilterEx(HWND hwnd, UINT msg, DWORD action, LPVOID info)
{
    (void)hwnd; (void)msg; (void)action;
    if (info && *(DWORD *)info >= 8) ((DWORD *)info)[1] = 0;     /* MSGFLTINFO_NONE */
    return TRUE;
}

USER BOOL ChangeWindowMessageFilter(UINT msg, DWORD flag) { (void)msg; (void)flag; return TRUE; }

/* queues are per thread and input is not shared between them yet */
USER BOOL AttachThreadInput(DWORD from, DWORD to, BOOL attach) { (void)from; (void)to; (void)attach; return TRUE; }

USER BOOL IsHungAppWindow(HWND hwnd) { (void)hwnd; return FALSE; }

USER UINT RealGetWindowClassW(HWND hwnd, LPWSTR buf, UINT cap)
{
    return (UINT)GetClassNameW(hwnd, buf, (int)cap);
}

/* CP_ACP is UTF-8: step over a whole sequence */
USER LPSTR CharNextExA(WORD cp, LPCSTR s, DWORD flags)
{
    (void)cp; (void)flags;
    if (!s || !*s) return (LPSTR)s;
    s++;
    while ((*s & 0xC0) == 0x80) s++;
    return (LPSTR)s;
}

/* ---------------- DeferWindowPos: a list applied at the end ---------------- */

USER BOOL IsWindow(HWND hwnd);
USER BOOL SetWindowPos(HWND hwnd, HWND after, int x, int y, int cx, int cy, UINT flags);

typedef struct { HWND hwnd, after; int x, y, cx, cy; UINT flags; } defer_pos;
typedef struct { int n, cap; defer_pos *pos; } defer_list;

USER HANDLE BeginDeferWindowPos(int count)
{
    if (count < 0) { set_error(ERROR_INVALID_PARAMETER); return NULL; }
    defer_list *l = u_malloc(sizeof *l);
    if (!l) return NULL;
    l->cap = count > 0 ? count : 4;
    l->pos = u_malloc(l->cap * sizeof *l->pos);
    if (!l->pos) { u_free(l); return NULL; }
    return l;
}

USER HANDLE DeferWindowPos(HANDLE h, HWND hwnd, HWND after, int x, int y, int cx, int cy, UINT flags)
{
    defer_list *l = h;
    if (!l) { set_error(ERROR_INVALID_PARAMETER); return NULL; }
    if (!IsWindow(hwnd)) { set_error(ERROR_INVALID_WINDOW_HANDLE); return NULL; }
    for (int i = 0; i < l->n; i++)                  /* the same window again: the later call wins */
        if (l->pos[i].hwnd == hwnd) {
            l->pos[i] = (defer_pos){ hwnd, after, x, y, cx, cy, flags };
            return l;
        }
    if (l->n == l->cap) {
        defer_pos *p = u_malloc(2 * l->cap * sizeof *p);
        if (!p) return NULL;
        memcpy(p, l->pos, l->n * sizeof *p);
        u_free(l->pos);
        l->pos = p;
        l->cap *= 2;
    }
    l->pos[l->n++] = (defer_pos){ hwnd, after, x, y, cx, cy, flags };
    return l;
}

USER BOOL EndDeferWindowPos(HANDLE h)
{
    defer_list *l = h;
    if (!l) { set_error(ERROR_INVALID_PARAMETER); return FALSE; }
    BOOL ok = TRUE;
    for (int i = 0; i < l->n; i++) {
        defer_pos *p = &l->pos[i];
        if (!SetWindowPos(p->hwnd, p->after, p->x, p->y, p->cx, p->cy, p->flags)) ok = FALSE;
    }
    u_free(l->pos);
    u_free(l);
    return ok;
}
