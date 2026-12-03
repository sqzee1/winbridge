/* chromium.c - user32 functions Chromium and Electron delay-load (phase
 * 10): string resources, hot keys, suspend/resume and pointer device
 * registration, input queries, display affinity and the window station
 * calls of the sandbox (which --no-sandbox never reaches).
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "user32.h"

HANDLE FindResourceW(HMODULE m, LPCWSTR name, LPCWSTR type);
HANDLE LoadResource(HMODULE m, HANDLE res);
void  *LockResource(HANDLE res);
DWORD  GetTickCount(void);
UINT   MapVirtualKeyW(UINT code, UINT type);
HMODULE GetModuleHandleW(LPCWSTR name);

/* RT_STRING: blocks of 16 counted strings, block id = id / 16 + 1 */
USER int LoadStringW(HINSTANCE inst, UINT id, LPWSTR buf, int cap)
{
    if (!inst) inst = GetModuleHandleW(NULL);
    HANDLE r = FindResourceW(inst, (LPCWSTR)(ULONG_PTR)((id >> 4) + 1), (LPCWSTR)(ULONG_PTR)6);
    const WCHAR *p = r ? LockResource(LoadResource(inst, r)) : NULL;
    if (!p) { if (buf && cap) buf[0] = 0; return 0; }
    for (UINT i = 0; i < (id & 15); i++) p += 1 + *p;
    int len = *p;
    if (!cap) {                                 /* read-only pointer into the resource */
        if (buf) *(const WCHAR **)buf = p + 1;
        return len;
    }
    if (!buf) return 0;
    if (len >= cap) len = cap - 1;
    for (int i = 0; i < len; i++) buf[i] = p[1 + i];
    buf[len] = 0;
    return len;
}

USER int LoadStringA(HINSTANCE inst, UINT id, LPSTR buf, int cap)
{
    WCHAR w[512];
    int n = LoadStringW(inst, id, w, 512);
    if (!buf || cap <= 0) return 0;
    int i = 0;
    for (; i < n && i < cap - 1; i++) buf[i] = w[i] < 0x80 ? (char)w[i] : '?';
    buf[i] = 0;
    return i;
}

USER LPSTR CharUpperA(LPSTR s)
{
    if ((ULONG_PTR)s >> 16 == 0) {             /* a single character */
        char c = (char)(ULONG_PTR)s;
        return (LPSTR)(ULONG_PTR)(uint8_t)(c >= 'a' && c <= 'z' ? c - 32 : c);
    }
    for (char *p = s; *p; p++) if (*p >= 'a' && *p <= 'z') *p -= 32;
    return s;
}

USER BOOL GetKeyboardLayoutNameW(LPWSTR name)
{
    static const WCHAR us[] = { '0','0','0','0','0','4','0','9',0 };
    for (int i = 0; i < 9; i++) name[i] = us[i];
    return TRUE;
}

USER UINT MapVirtualKeyExW(UINT code, UINT type, HANDLE layout) { (void)layout; return MapVirtualKeyW(code, type); }

typedef struct { UINT cbSize; DWORD dwTime; } LASTINPUTINFO;
USER BOOL GetLastInputInfo(LASTINPUTINFO *li)
{
    if (!li || li->cbSize != sizeof *li) return FALSE;
    li->dwTime = GetTickCount();
    return TRUE;
}

/* synthesized input is not delivered */
USER UINT SendInput(UINT n, void *inputs, int size) { (void)inputs; (void)size; return n ? 0 : 0; }
USER BOOL SetKeyboardState(BYTE *state) { (void)state; return TRUE; }
USER DWORD GetGuiResources(HANDLE process, DWORD flags) { (void)process; (void)flags; return 64; }

USER BOOL RegisterHotKey(HWND hwnd, int id, UINT mods, UINT vk) { (void)hwnd; (void)id; (void)mods; (void)vk; return TRUE; }
USER BOOL UnregisterHotKey(HWND hwnd, int id) { (void)hwnd; (void)id; return TRUE; }

USER HANDLE RegisterSuspendResumeNotification(HANDLE recipient, DWORD flags)
{
    (void)flags;
    return recipient ? recipient : (HANDLE)1;
}
USER BOOL UnregisterSuspendResumeNotification(HANDLE h) { (void)h; return TRUE; }

USER BOOL GetWindowDisplayAffinity(HWND hwnd, DWORD *aff) { (void)hwnd; *aff = 0; return TRUE; }
USER BOOL SetWindowDisplayAffinity(HWND hwnd, DWORD aff) { (void)hwnd; (void)aff; return TRUE; }
USER BOOL IsWindowArranged(HWND hwnd) { (void)hwnd; return FALSE; }

/* no pen or touch devices: every pointer is the mouse */
USER BOOL GetPointerType(uint32_t id, DWORD *type) { (void)id; *type = 4; /* PT_MOUSE */ return TRUE; }
USER BOOL GetPointerDevices(uint32_t *count, void *devices) { (void)devices; *count = 0; return TRUE; }
USER BOOL GetPointerDevice(HANDLE device, void *info) { (void)device; (void)info; return FALSE; }
USER BOOL GetPointerPenInfo(uint32_t id, void *info) { (void)id; (void)info; return FALSE; }
USER BOOL RegisterPointerDeviceNotifications(HWND hwnd, BOOL range) { (void)hwnd; (void)range; return TRUE; }

USER LRESULT DefRawInputProc(void *inputs, int n, UINT size) { (void)inputs; (void)n; (void)size; return 0; }

USER BOOL DrawEdge(HDC hdc, RECT *r, UINT edge, UINT flags) { (void)hdc; (void)r; (void)edge; (void)flags; return TRUE; }
USER BOOL DrawFrameControl(HDC hdc, RECT *r, UINT type, UINT state) { (void)hdc; (void)r; (void)type; (void)state; return TRUE; }

/* window stations and desktops: one of each, never switched */
USER HANDLE CreateWindowStationW(LPCWSTR name, DWORD flags, DWORD access, void *sa)
{
    (void)name; (void)flags; (void)access; (void)sa;
    return (HANDLE)0x10;
}
USER BOOL CloseWindowStation(HANDLE h) { (void)h; return TRUE; }
USER BOOL SetProcessWindowStation(HANDLE h) { (void)h; return TRUE; }
USER HANDLE CreateDesktopW(LPCWSTR name, LPCWSTR dev, void *mode, DWORD flags, DWORD access, void *sa)
{
    (void)name; (void)dev; (void)mode; (void)flags; (void)access; (void)sa;
    return (HANDLE)0x14;
}
USER BOOL SetThreadDesktop(HANDLE h) { (void)h; return TRUE; }

USER BOOL GetKeyboardLayoutNameA(LPSTR name)
{
    static const char us[] = "00000409";
    for (int i = 0; i < 9; i++) name[i] = us[i];
    return TRUE;
}
USER HANDLE ActivateKeyboardLayout(HANDLE layout, UINT flags) { (void)flags; return layout ? layout : (HANDLE)0x04090409; }
