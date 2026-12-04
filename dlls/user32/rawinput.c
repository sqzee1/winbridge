/* rawinput.c - raw input, accessibility events, window stations (phase 9a).
 *
 * Raw input: registrations are accepted and remembered, and the device
 * list names one mouse and one keyboard, but no WM_INPUT is generated
 * yet, so programs keep getting the ordinary mouse and key messages.
 * WinEvent hooks are accepted and never fire (there is no accessibility
 * layer). The process has one window station, WinSta0, and one desktop,
 * Default, both visible.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "user32.h"

#define WM_PRINT          0x0317
#define PRF_CHECKVISIBLE  0x01
#define PRF_NONCLIENT     0x02
#define PRF_CLIENT        0x04
#define PRF_ERASEBKGND    0x08
#define PRF_CHILDREN      0x10
#define ERROR_INVALID_HANDLE_ 6

static size_t slen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
static size_t wlen(const WCHAR *s) { size_t n = 0; while (s[n]) n++; return n; }

/* ---------------- raw input ---------------- */

typedef struct {
    USHORT usUsagePage, usUsage;
    DWORD  dwFlags;
    HWND   hwndTarget;
} RAWINPUTDEVICE;

typedef struct {
    HANDLE hDevice;
    DWORD  dwType;
} RAWINPUTDEVICELIST;

#define RIM_TYPEMOUSE    0
#define RIM_TYPEKEYBOARD 1
#define RIDI_DEVICENAME  0x20000007
#define RIDI_DEVICEINFO  0x2000000b
#define RIDEV_REMOVE     0x00000001

/* pseudo device handles */
#define DEV_MOUSE    ((HANDLE)(ULONG_PTR)0x00010041)
#define DEV_KEYBOARD ((HANDLE)(ULONG_PTR)0x00010043)

static RAWINPUTDEVICE registered[8];
static UINT n_registered;

USER BOOL RegisterRawInputDevices(const RAWINPUTDEVICE *devs, UINT n, UINT size)
{
    if (!devs || size != sizeof(RAWINPUTDEVICE)) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    for (UINT i = 0; i < n; i++) {
        UINT k;
        for (k = 0; k < n_registered; k++)
            if (registered[k].usUsagePage == devs[i].usUsagePage && registered[k].usUsage == devs[i].usUsage) break;
        if (devs[i].dwFlags & RIDEV_REMOVE) {
            if (k < n_registered) registered[k] = registered[--n_registered];
            continue;
        }
        if (k == n_registered) {
            if (n_registered == sizeof registered / sizeof registered[0]) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return FALSE; }
            n_registered++;
        }
        registered[k] = devs[i];
    }
    /* the generic mouse (page 1, usage 2) gets WM_INPUT from the host */
    ULONG_PTR raw = 0;
    for (UINT k = 0; k < n_registered; k++)
        if (registered[k].usUsagePage == 1 && registered[k].usUsage == 2)
            raw = (registered[k].hwndTarget ? (ULONG_PTR)registered[k].hwndTarget & 0xFFFFFFFFu : 1) |
                  ((ULONG_PTR)registered[k].dwFlags << 32);
    HANDLE old;
    NtUserSetThreadState(WB_TS_RAWMOUSE, (HANDLE)raw, &old);
    return TRUE;
}

USER UINT GetRegisteredRawInputDevices(RAWINPUTDEVICE *devs, UINT *n, UINT size)
{
    if (!n || size != sizeof(RAWINPUTDEVICE)) { SetLastError(ERROR_INVALID_PARAMETER); return (UINT)-1; }
    if (!devs || *n < n_registered) {
        UINT had = *n;
        *n = n_registered;
        if (devs || had) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return (UINT)-1; }
        return 0;
    }
    for (UINT i = 0; i < n_registered; i++) devs[i] = registered[i];
    return n_registered;
}

USER UINT GetRawInputDeviceList(RAWINPUTDEVICELIST *list, UINT *n, UINT size)
{
    if (!n || size != sizeof(RAWINPUTDEVICELIST)) { SetLastError(ERROR_INVALID_PARAMETER); return (UINT)-1; }
    if (!list) { *n = 2; return 0; }
    if (*n < 2) { *n = 2; SetLastError(ERROR_INSUFFICIENT_BUFFER); return (UINT)-1; }
    list[0].hDevice = DEV_MOUSE;    list[0].dwType = RIM_TYPEMOUSE;
    list[1].hDevice = DEV_KEYBOARD; list[1].dwType = RIM_TYPEKEYBOARD;
    return 2;
}

typedef struct {
    DWORD cbSize, dwType;
    union {
        struct { DWORD dwId, dwNumberOfButtons, dwSampleRate; BOOL fHasHorizontalWheel; } mouse;
        struct { DWORD dwType, dwSubType, dwKeyboardMode, dwNumberOfFunctionKeys, dwNumberOfIndicators, dwNumberOfKeysTotal; } keyboard;
    };
} RID_DEVICE_INFO;

static UINT device_info(HANDLE dev, UINT cmd, void *data, UINT *size, int wide)
{
    if (!size || (dev != DEV_MOUSE && dev != DEV_KEYBOARD)) { SetLastError(ERROR_INVALID_HANDLE_); return (UINT)-1; }
    if (cmd == RIDI_DEVICENAME) {
        static const char mouse[] = "\\\\?\\HID#VID_0000&PID_0000#WinBridge#{378de44c-56ef-11d1-bc8c-00a0c91405dd}";
        static const char kbd[] = "\\\\?\\HID#VID_0000&PID_0001#WinBridge#{884b96c3-56ef-11d1-bc8c-00a0c91405dd}";
        const char *name = dev == DEV_MOUSE ? mouse : kbd;
        UINT len = (UINT)slen(name) + 1;                 /* characters, with the NUL */
        if (!data || *size < len) { *size = len; if (data) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return (UINT)-1; } return 0; }
        for (UINT i = 0; i < len; i++) {
            if (wide) ((WCHAR *)data)[i] = (WCHAR)name[i];
            else ((char *)data)[i] = name[i];
        }
        return len;
    }
    if (cmd == RIDI_DEVICEINFO) {
        UINT need = sizeof(RID_DEVICE_INFO);
        if (!data || *size < need) { *size = need; if (data) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return (UINT)-1; } return 0; }
        RID_DEVICE_INFO *i = data;
        memset(i, 0, need);
        i->cbSize = need;
        if (dev == DEV_MOUSE) {
            i->dwType = RIM_TYPEMOUSE;
            i->mouse.dwId = 256;
            i->mouse.dwNumberOfButtons = 5;
            i->mouse.dwSampleRate = 0;
            i->mouse.fHasHorizontalWheel = TRUE;
        } else {
            i->dwType = RIM_TYPEKEYBOARD;
            i->keyboard.dwType = 81;                         /* enhanced 101/102-key */
            i->keyboard.dwKeyboardMode = 1;
            i->keyboard.dwNumberOfFunctionKeys = 12;
            i->keyboard.dwNumberOfIndicators = 3;
            i->keyboard.dwNumberOfKeysTotal = 101;
        }
        return need;
    }
    SetLastError(ERROR_INVALID_PARAMETER);
    return (UINT)-1;
}

USER UINT GetRawInputDeviceInfoA(HANDLE dev, UINT cmd, void *data, UINT *size) { return device_info(dev, cmd, data, size, 0); }
USER UINT GetRawInputDeviceInfoW(HANDLE dev, UINT cmd, void *data, UINT *size) { return device_info(dev, cmd, data, size, 1); }

BOOL PeekMessageW(MSG *msg, HWND hwnd, UINT min, UINT max, UINT flags);

/* WM_INPUT carries the mouse event in its HRAWINPUT (see WB_RAW_PACK) */
typedef struct { DWORD dwType, dwSize; HANDLE hDevice; WPARAM wParam; } RAWINPUTHEADER;
typedef struct {
    USHORT usFlags;
    union { ULONG ulButtons; struct { USHORT usButtonFlags, usButtonData; }; };
    ULONG ulRawButtons;
    LONG lLastX, lLastY;
    ULONG ulExtraInformation;
} RAWMOUSE;
typedef struct { RAWINPUTHEADER header; union { RAWMOUSE mouse; BYTE pad[24]; } data; } RAWINPUT;

#define RID_INPUT  0x10000003
#define RID_HEADER 0x10000005
#define WM_INPUT_  0x00FF
#define ERROR_INSUFFICIENT_BUFFER_ 122

static void fill_raw(RAWINPUT *r, ULONGLONG v)
{
    memset(r, 0, sizeof *r);
    r->header.dwType = RIM_TYPEMOUSE;
    r->header.dwSize = sizeof *r;
    r->header.hDevice = DEV_MOUSE;
    r->header.wParam = 0;                                    /* RIM_INPUT */
    r->data.mouse.usFlags = 0;                               /* MOUSE_MOVE_RELATIVE */
    r->data.mouse.lLastX = (int16_t)(uint16_t)v;
    r->data.mouse.lLastY = (int16_t)(uint16_t)(v >> 16);
    r->data.mouse.usButtonFlags = (USHORT)(v >> 32);
    USHORT d = (USHORT)((v >> 48) & 0x7FFF);
    r->data.mouse.usButtonData = (USHORT)(d & 0x4000 ? d | 0x8000 : d);   /* 15-bit signed */
}

USER UINT GetRawInputData(HANDLE input, UINT cmd, void *data, UINT *size, UINT header_size)
{
    ULONGLONG v = (ULONGLONG)(ULONG_PTR)input;
    if (!(v & WB_RAW_MARK)) { SetLastError(ERROR_INVALID_HANDLE_); return (UINT)-1; }
    if (!size || header_size != sizeof(RAWINPUTHEADER) || (cmd != RID_INPUT && cmd != RID_HEADER)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return (UINT)-1;
    }
    UINT need = cmd == RID_INPUT ? sizeof(RAWINPUT) : sizeof(RAWINPUTHEADER);
    if (!data) { *size = need; return 0; }
    if (*size < need) { SetLastError(ERROR_INSUFFICIENT_BUFFER_); return (UINT)-1; }
    RAWINPUT r;
    fill_raw(&r, v);
    memcpy(data, &r, need);
    return need;
}

/* the WM_INPUT messages still queued, oldest first */
USER UINT GetRawInputBuffer(void *data, UINT *size, UINT header_size)
{
    if (!size || header_size != sizeof(RAWINPUTHEADER)) { SetLastError(ERROR_INVALID_PARAMETER); return (UINT)-1; }
    MSG m;
    if (!data) {
        *size = PeekMessageW(&m, NULL, WM_INPUT_, WM_INPUT_, PM_NOREMOVE) ? sizeof(RAWINPUT) : 0;
        return 0;
    }
    UINT n = 0, max = *size / sizeof(RAWINPUT);
    if (!max) { *size = sizeof(RAWINPUT); SetLastError(ERROR_INSUFFICIENT_BUFFER_); return (UINT)-1; }
    while (n < max && PeekMessageW(&m, NULL, WM_INPUT_, WM_INPUT_, PM_REMOVE))
        if ((ULONGLONG)m.lParam & WB_RAW_MARK) fill_raw((RAWINPUT *)data + n++, (ULONGLONG)m.lParam);
    return n;
}

/* ---------------- input message source ---------------- */

typedef struct { int deviceType, originId; } INPUT_MESSAGE_SOURCE;

USER BOOL GetCurrentInputMessageSource(INPUT_MESSAGE_SOURCE *src)
{
    if (!src) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    src->deviceType = 0;                                     /* IMDT_UNAVAILABLE */
    src->originId = 0;                                       /* IMO_UNAVAILABLE */
    return TRUE;
}

/* ---------------- WinEvent hooks ---------------- */

static LONG next_hook;

USER HANDLE SetWinEventHook(DWORD min, DWORD max, HANDLE module, void *proc, DWORD pid, DWORD tid, DWORD flags)
{
    (void)module; (void)pid; (void)tid; (void)flags;
    if (!proc || min > max) { SetLastError(ERROR_INVALID_PARAMETER); return NULL; }
    return (HANDLE)(ULONG_PTR)(0x5745000 + 4 * (ULONG)__atomic_add_fetch(&next_hook, 1, __ATOMIC_RELAXED));
}

USER BOOL UnhookWinEvent(HANDLE hook)
{
    ULONG_PTR h = (ULONG_PTR)hook;
    return h > 0x5745000 && h <= 0x5745000 + 4 * (ULONG_PTR)next_hook;
}

USER void NotifyWinEvent(DWORD event, HWND hwnd, LONG obj, LONG child) { (void)event; (void)hwnd; (void)obj; (void)child; }

/* ---------------- shell window and printing ---------------- */

USER HWND GetShellWindow(void) { return NULL; }       /* no shell (Explorer) is running */

USER BOOL PrintWindow(HWND hwnd, HDC hdc, UINT flags)
{
    (void)flags;
    if (!hwnd || !hdc) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    SendMessageW(hwnd, WM_PRINT, (WPARAM)hdc, PRF_NONCLIENT | PRF_CLIENT | PRF_ERASEBKGND | PRF_CHILDREN);
    return TRUE;
}

/* ---------------- window station and desktop ---------------- */

#define WINSTA_HANDLE  ((HANDLE)(ULONG_PTR)0x7FFFFF20)
#define DESKTOP_HANDLE ((HANDLE)(ULONG_PTR)0x7FFFFF24)
#define UOI_FLAGS 1
#define UOI_NAME  2
#define UOI_TYPE  3
#define UOI_IO    6
#define WSF_VISIBLE 1

USER HANDLE GetProcessWindowStation(void) { return WINSTA_HANDLE; }
USER HANDLE GetThreadDesktop(DWORD tid) { (void)tid; return DESKTOP_HANDLE; }
USER HANDLE OpenInputDesktop(DWORD flags, BOOL inherit, DWORD access) { (void)flags; (void)inherit; (void)access; return DESKTOP_HANDLE; }
USER BOOL CloseDesktop(HANDLE h) { return h == DESKTOP_HANDLE; }

typedef struct { BOOL fInherit, fReserved; DWORD dwFlags; } USEROBJECTFLAGS;

USER BOOL GetUserObjectInformationW(HANDLE obj, int index, void *info, DWORD len, DWORD *needed)
{
    if (obj != WINSTA_HANDLE && obj != DESKTOP_HANDLE) { SetLastError(ERROR_INVALID_HANDLE_); return FALSE; }
    const WCHAR *str = NULL;
    switch (index) {
    case UOI_FLAGS: {
        if (needed) *needed = sizeof(USEROBJECTFLAGS);
        if (!info || len < sizeof(USEROBJECTFLAGS)) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
        USEROBJECTFLAGS *f = info;
        f->fInherit = FALSE;
        f->fReserved = FALSE;
        f->dwFlags = obj == WINSTA_HANDLE ? WSF_VISIBLE : 0;
        return TRUE;
    }
    case UOI_IO: {
        if (needed) *needed = sizeof(BOOL);
        if (!info || len < sizeof(BOOL)) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
        *(BOOL *)info = TRUE;                               /* receives input */
        return TRUE;
    }
    case UOI_NAME: str = obj == WINSTA_HANDLE ? u"WinSta0" : u"Default"; break;
    case UOI_TYPE: str = obj == WINSTA_HANDLE ? u"WindowStation" : u"Desktop"; break;
    default: SetLastError(ERROR_INVALID_PARAMETER); return FALSE;
    }
    DWORD bytes = (DWORD)(wlen(str) + 1) * sizeof(WCHAR);
    if (needed) *needed = bytes;
    if (!info || len < bytes) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
    memcpy(info, str, bytes);
    return TRUE;
}

USER BOOL GetUserObjectInformationA(HANDLE obj, int index, void *info, DWORD len, DWORD *needed)
{
    if (index != UOI_NAME && index != UOI_TYPE) return GetUserObjectInformationW(obj, index, info, len, needed);
    WCHAR w[32];
    DWORD wn;
    if (!GetUserObjectInformationW(obj, index, w, sizeof w, &wn)) return FALSE;
    DWORD n = wn / sizeof(WCHAR);
    if (needed) *needed = n;
    if (!info || len < n) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
    for (DWORD i = 0; i < n; i++) ((char *)info)[i] = (char)w[i];
    return TRUE;
}
