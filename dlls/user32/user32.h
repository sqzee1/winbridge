/* user32.h - internal header of WinBridge user32.dll.
 *
 * user32 is thin: window classes, windows, queues, timers and paint state
 * live in the host window manager (src/wbcore/window.c, the NtUser*
 * services). This DLL runs window procedures, converts ANSI <-> Unicode
 * messages, pumps sent messages while waiting, and draws through gdi32.
 *
 * Messages travel in Unicode form; a window whose procedure was set
 * through an A function (RegisterClassA, SetWindowLongPtrA) gets them
 * converted right before its procedure is called.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef WB_USER32_H
#define WB_USER32_H

#include "wb/ntdllapi.h"
#include "wb/usertypes.h"

#define USER __attribute__((used))      /* exported through user32.def */

/* ---- constants not in usertypes.h ---- */
#define WM_LBUTTONUP      0x0202
#define WM_RBUTTONDOWN    0x0204
#define WM_DEADCHAR       0x0103
#define WM_SYSDEADCHAR    0x0107
#define WM_UNICHAR        0x0109
#define WM_STYLECHANGING  0x007C
#define WM_STYLECHANGED   0x007D
#define WM_GETICON        0x007F
#define WM_CANCELMODE     0x001F
#define WM_CHILDACTIVATE  0x0022
#define WM_QUERYENDSESSION 0x0011
#define WM_CTLCOLORMSGBOX 0x0132
#define UNICODE_NOCHAR    0xFFFF

#define SC_KEYMENU        0xF100
#define VK_F4             0x73
#define VK_MENU           0x12

#define CS_DBLCLKS        0x0008
#define WS_EX_TOPMOST     0x00000008

#define GCLP_HCURSOR      (-12)
#define GCW_ATOM          (-32)
#define GWLP_CLASS_BASE   (-1000)        /* NtUserGetWindowLong: class field = -1000 + GCL* index */

#define SW_SHOWMINIMIZED  2
#define SW_SHOWMAXIMIZED  3
#define SW_MAXIMIZE       3
#define SW_SHOWMINNOACTIVE 7
#define SW_RESTORE        9
#define SW_SHOWDEFAULT    10

#define SWP_NOREDRAW      0x0008
#define SWP_FRAMECHANGED  0x0020
#define SWP_NOOWNERZORDER 0x0200

#define RDW_INVALIDATE    0x0001
#define RDW_INTERNALPAINT 0x0002
#define RDW_ERASE         0x0004
#define RDW_VALIDATE      0x0008
#define RDW_NOERASE       0x0020
#define RDW_ALLCHILDREN   0x0080
#define RDW_UPDATENOW     0x0100
#define RDW_ERASENOW      0x0200
#define RDW_FRAME         0x0400

#define GW_HWNDFIRST 0
#define GW_HWNDLAST  1
#define GW_HWNDNEXT  2
#define GW_HWNDPREV  3
#define GW_OWNER     4
#define GW_CHILD     5
#define GA_PARENT    1
#define GA_ROOT      2
#define GA_ROOTOWNER 3

#define QS_KEY            0x0001
#define QS_MOUSEMOVE      0x0002
#define QS_MOUSEBUTTON    0x0004
#define QS_POSTMESSAGE    0x0008
#define QS_TIMER          0x0010
#define QS_PAINT          0x0020
#define QS_SENDMESSAGE    0x0040
#define QS_HOTKEY         0x0080
#define QS_ALLINPUT       0x04FF
#define MWMO_WAITALL      0x0001
#define MWMO_ALERTABLE    0x0002
#define MWMO_INPUTAVAILABLE 0x0004

#define WAIT_OBJECT_0     0x00000000u
#define WAIT_TIMEOUT      0x00000102u
#define WAIT_FAILED       0xFFFFFFFFu
#define INFINITE          0xFFFFFFFFu

#define SMTO_NORMAL       0x0000

#define ETO_OPAQUE        0x0002
#define ETO_CLIPPED       0x0004
#define DT_END_ELLIPSIS   0x8000
#define DT_HIDEPREFIX     0x00100000

#define MB_OK                0x0
#define MB_OKCANCEL          0x1
#define MB_ABORTRETRYIGNORE  0x2
#define MB_YESNOCANCEL       0x3
#define MB_YESNO             0x4
#define MB_RETRYCANCEL       0x5
#define MB_CANCELTRYCONTINUE 0x6
#define IDOK     1
#define IDCANCEL 2
#define IDABORT  3
#define IDRETRY  4
#define IDIGNORE 5
#define IDYES    6
#define IDNO     7

#define COLOR_MAX 31

/* Win32 errors */
#define ERROR_INVALID_PARAMETER       87
#define ERROR_NOT_ENOUGH_MEMORY       8
#define ERROR_INVALID_WINDOW_HANDLE   1400
#define ERROR_TLW_WITH_WSCHILD        1406
#define ERROR_CLASS_ALREADY_EXISTS    1410
#define ERROR_CLASS_DOES_NOT_EXIST    1411
#define ERROR_CLASS_HAS_WINDOWS       1412
#define ERROR_INVALID_INDEX           1413
#define ERROR_NOT_FOUND               1168

#define STATUS_CANNOT_FIND_CLASS_ ((NTSTATUS)0xC0000034)

/* ---- process-side bookkeeping (per HWND index; all windows of the host are ours) ---- */
#define MAX_WINDOWS 4096
#define MAX_CLASSES 256
#define CLASS_ATOM_BASE 0xC000

typedef struct {
    uint32_t hwnd;               /* 0 = free */
    uint32_t parent;             /* children: parent HWND */
    uint8_t  ansi;               /* procedure expects ANSI messages */
    uint8_t  destroying;
} wininfo;

wininfo *win_info(HWND hwnd);              /* NULL if not a window handle value */
int      win_valid(HWND hwnd);
int      class_is_ansi(ATOM atom);
void     class_set_ansi(ATOM atom, int ansi);

/* main.c */
void   *u_malloc(size_t n);
void    u_free(void *p);
void    set_nt_error(NTSTATUS st);
void    set_error(DWORD e);
int     wstrlen(const WCHAR *s);
WCHAR  *a_to_w(LPCSTR s);                   /* heap copy; NULL in, NULL out; atoms pass through */
void    free_conv(const void *converted, const void *orig);

/* message.c */
LRESULT call_window(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);       /* Unicode message to hwnd's procedure */
LRESULT call_proc(WNDPROC proc, int ansi, HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
LRESULT send_w(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

/* main.c */
extern HWND nccalc_default;
void    frame_check(HWND hwnd);

/* input.c */
void    nc_translate(MSG *m);                                         /* WM_NCHITTEST routing of a mouse message */
int     def_nc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, LRESULT *r); /* DefWindowProc: non-client, cursor, syscommand */

/* dpi.c */
void    dpi_from_manifest(void);
UINT    GetDpiForSystem(void);
int     GetSystemMetricsForDpi(int index, UINT dpi);
BOOL    AdjustWindowRectEx(RECT *r, DWORD style, BOOL menu, DWORD exstyle);

/* system.c */
void    props_destroy(HWND hwnd);
void    hooks_getmessage(MSG *m, int removed);                       /* WH_GETMESSAGE */

/* ---- exports used across files ---- */
LRESULT DefWindowProcW(HWND, UINT, WPARAM, LPARAM);
LRESULT SendMessageW(HWND, UINT, WPARAM, LPARAM);
BOOL    PostMessageW(HWND, UINT, WPARAM, LPARAM);
BOOL    DestroyWindow(HWND);
BOOL    ShowWindow(HWND, int);
BOOL    GetClientRect(HWND, RECT *);
BOOL    GetWindowRect(HWND, RECT *);
LONG_PTR GetWindowLongPtrW(HWND, int);
LONG_PTR SetWindowLongPtrW(HWND, int, LONG_PTR);
ULONG_PTR GetClassLongPtrW(HWND, int);
HDC     BeginPaint(HWND, PAINTSTRUCT *);
BOOL    EndPaint(HWND, const PAINTSTRUCT *);
int     FillRect(HDC, const RECT *, HBRUSH);
HBRUSH  GetSysColorBrush(int);
DWORD   GetSysColor(int);
BOOL    UpdateWindow(HWND);
BOOL    IsWindowVisible(HWND);
HWND    GetParent(HWND);
BOOL    IsChild(HWND, HWND);
HWND    GetAncestor(HWND, UINT);
HWND    SetActiveWindow(HWND);
HWND    GetDesktopWindow(void);
BOOL    GetCursorPos(POINT *);
int     GetSystemMetrics(int);
int     GetClassNameW(HWND, LPWSTR, int);
DWORD   GetWindowThreadProcessId(HWND, LPDWORD);
UINT    RegisterWindowMessageW(LPCWSTR);
BOOL    IntersectRect(RECT *, const RECT *, const RECT *);

/* ---- gdi32 ---- */
HGDIOBJ  SelectObject(HDC, HGDIOBJ);
BOOL     PatBlt(HDC, int, int, int, int, DWORD);
HBRUSH   CreateSolidBrush(COLORREF);
BOOL     GetTextExtentPoint32W(HDC, LPCWSTR, int, SIZE *);
BOOL     GetTextMetricsW(HDC, TEXTMETRICW *);
BOOL     ExtTextOutW(HDC, int, int, UINT, const RECT *, LPCWSTR, UINT, const INT *);
UINT     SetTextAlign(HDC, UINT);
COLORREF SetTextColor(HDC, COLORREF);
int      SetBkMode(HDC, int);

/* ---- kernel32 ---- */
void   SetLastError(DWORD e);
DWORD  GetLastError(void);
DWORD  GetTickCount(void);
DWORD  GetCurrentThreadId(void);
HANDLE GetStdHandle(DWORD which);
BOOL   WriteFile(HANDLE h, LPCVOID buf, DWORD n, LPDWORD written, void *ov);
DWORD  WaitForMultipleObjectsEx(DWORD count, const HANDLE *handles, BOOL all, DWORD ms, BOOL alertable);
int    MultiByteToWideChar(UINT cp, DWORD flags, LPCSTR src, int len, LPWSTR dst, int cap);
int    WideCharToMultiByte(UINT cp, DWORD flags, LPCWSTR src, int len, LPSTR dst, int cap, LPCSTR def, LPBOOL used);

/* crt */
void *memcpy(void *d, const void *s, size_t n);
void *memset(void *d, int c, size_t n);
void *memmove(void *d, const void *s, size_t n);

static inline HWND hwnd_of(uint64_t v) { return (HWND)(uintptr_t)v; }

/* extra.c: the character a key makes on the US layout, 0 if none */
WCHAR us_char(UINT vk, const BYTE *keys);

#endif
