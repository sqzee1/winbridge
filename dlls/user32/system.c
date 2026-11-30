/* system.c - clipboard, monitors and display settings, window properties,
 * hooks, layered windows, window placement and the menu functions that
 * frameworks call on every window before phase 7d brings real menus.
 *
 * The clipboard lives in the host (shared by the process's threads and
 * published to the Wayland selection as text on CloseClipboard). Data
 * handed to SetClipboardData is copied there; GetClipboardData returns a
 * GlobalAlloc copy kept until the clipboard is closed. CF_TEXT/CF_OEMTEXT
 * and CF_UNICODETEXT are synthesized from each other.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "user32.h"
#include "wb/guiinfo.h"

#define CF_TEXT        1
#define CF_OEMTEXT     7
#define CF_UNICODETEXT 13

/* kernel32 */
HANDLE GlobalAlloc(UINT, SIZE_T);
HANDLE GlobalFree(HANDLE);
LPVOID GlobalLock(HANDLE);
BOOL   GlobalUnlock(HANDLE);
SIZE_T GlobalSize(HANDLE);

/* gdi32 */
HGDIOBJ GetCurrentObject(HDC, UINT);
BOOL    DeleteObject(HGDIOBJ);
void   *WbGdiBitmapBits(HBITMAP h, int *w, int *hgt, int *stride_bytes);

USER BOOL IsZoomed(HWND hwnd);
USER BOOL IsIconic(HWND hwnd);
USER BOOL SetWindowPos(HWND hwnd, HWND after, int x, int y, int cx, int cy, UINT flags);

/* ================================================================ clipboard */

static HANDLE cb_given[32];           /* GetClipboardData results, freed on close */
static int    cb_ngiven;
static HANDLE cb_set[64];             /* SetClipboardData handles: the system owns them */
static int    cb_nset;

static void cb_drop_given(void)
{
    for (int i = 0; i < cb_ngiven; i++) GlobalFree(cb_given[i]);
    cb_ngiven = 0;
}

static BOOL cb_call(ULONG op, HWND hwnd, UINT fmt, void *data, ULONG size, ULONG *out)
{
    NTSTATUS st = NtUserWbClipboard(op, hwnd, fmt, data, size, out);
    if (!NT_SUCCESS(st)) { set_nt_error(st); return FALSE; }
    return TRUE;
}

static int cb_has_raw(UINT fmt)
{
    ULONG v = 0;
    return NT_SUCCESS(NtUserWbClipboard(WB_CB_HAS, NULL, fmt, NULL, 0, &v)) && v;
}

USER BOOL OpenClipboard(HWND hwnd) { return cb_call(WB_CB_OPEN, hwnd, 0, NULL, 0, NULL); }

USER BOOL CloseClipboard(void)
{
    BOOL r = cb_call(WB_CB_CLOSE, NULL, 0, NULL, 0, NULL);
    cb_drop_given();
    return r;
}

USER BOOL EmptyClipboard(void)
{
    if (!cb_call(WB_CB_EMPTY, NULL, 0, NULL, 0, NULL)) return FALSE;
    for (int i = 0; i < cb_nset; i++) GlobalFree(cb_set[i]);
    cb_nset = 0;
    return TRUE;
}

USER HANDLE SetClipboardData(UINT fmt, HANDLE mem)
{
    if (!mem) {                                       /* delayed rendering: not supported */
        set_error(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    SIZE_T size = GlobalSize(mem);
    void *p = GlobalLock(mem);
    BOOL ok = p && cb_call(WB_CB_SET, NULL, fmt, p, (ULONG)size, NULL);
    GlobalUnlock(mem);
    if (!ok) return NULL;
    if (cb_nset < 64) cb_set[cb_nset++] = mem;
    return mem;
}

static HANDLE cb_fetch(UINT fmt)
{
    ULONG size = 0;
    NTSTATUS st = NtUserWbClipboard(WB_CB_GET, NULL, fmt, NULL, 0, &size);
    if (st != STATUS_BUFFER_TOO_SMALL || !size) return NULL;
    HANDLE h = GlobalAlloc(0x0040 /* GMEM_ZEROINIT */, size + 2);
    if (!h) return NULL;
    void *p = GlobalLock(h);
    st = NtUserWbClipboard(WB_CB_GET, NULL, fmt, p, size, &size);
    GlobalUnlock(h);
    if (!NT_SUCCESS(st)) { GlobalFree(h); return NULL; }
    return h;
}

static HANDLE cb_keep(HANDLE h)
{
    if (!h) return NULL;
    if (cb_ngiven == 32) cb_drop_given();
    cb_given[cb_ngiven++] = h;
    return h;
}

USER HANDLE GetClipboardData(UINT fmt)
{
    HANDLE h = cb_fetch(fmt);
    if (h) return cb_keep(h);
    if (fmt == CF_TEXT || fmt == CF_OEMTEXT) {
        HANDLE w = cb_fetch(CF_UNICODETEXT);
        if (!w) return NULL;
        const WCHAR *ws = GlobalLock(w);
        int n = WideCharToMultiByte(fmt == CF_OEMTEXT ? 1 : 0, 0, ws, -1, NULL, 0, NULL, NULL);
        HANDLE a = n > 0 ? GlobalAlloc(0x0040, (SIZE_T)n) : NULL;
        if (a) { WideCharToMultiByte(fmt == CF_OEMTEXT ? 1 : 0, 0, ws, -1, GlobalLock(a), n, NULL, NULL); GlobalUnlock(a); }
        GlobalUnlock(w);
        GlobalFree(w);
        return cb_keep(a);
    }
    if (fmt == CF_UNICODETEXT) {
        HANDLE a = cb_fetch(CF_TEXT);
        if (!a) a = cb_fetch(CF_OEMTEXT);
        if (!a) return NULL;
        const char *s = GlobalLock(a);
        int n = MultiByteToWideChar(0, 0, s, -1, NULL, 0);
        HANDLE w = n > 0 ? GlobalAlloc(0x0040, (SIZE_T)n * 2) : NULL;
        if (w) { MultiByteToWideChar(0, 0, s, -1, GlobalLock(w), n); GlobalUnlock(w); }
        GlobalUnlock(a);
        GlobalFree(a);
        return cb_keep(w);
    }
    return NULL;
}

static int is_text(UINT f) { return f == CF_TEXT || f == CF_OEMTEXT || f == CF_UNICODETEXT; }

USER BOOL IsClipboardFormatAvailable(UINT fmt)
{
    if (cb_has_raw(fmt)) return TRUE;
    return is_text(fmt) && (cb_has_raw(CF_UNICODETEXT) || cb_has_raw(CF_TEXT) || cb_has_raw(CF_OEMTEXT));
}

/* the stored formats plus the synthesized text ones */
static int cb_formats(ULONG *out, int cap)
{
    ULONG n = 0;
    if (!NT_SUCCESS(NtUserWbClipboard(WB_CB_FORMATS, NULL, 0, out, (ULONG)cap - 3, &n))) return 0;
    if ((int)n > cap - 3) n = (ULONG)cap - 3;
    int text = 0;
    for (ULONG i = 0; i < n; i++) if (is_text(out[i])) text = 1;
    if (text) {
        static const UINT t[] = { CF_UNICODETEXT, CF_TEXT, CF_OEMTEXT };
        for (int k = 0; k < 3; k++) {
            int have = 0;
            for (ULONG i = 0; i < n; i++) if (out[i] == t[k]) have = 1;
            if (!have) out[n++] = t[k];
        }
    }
    return (int)n;
}

USER int CountClipboardFormats(void)
{
    ULONG f[40];
    return cb_formats(f, 40);
}

USER UINT EnumClipboardFormats(UINT prev)
{
    ULONG f[40];
    int n = cb_formats(f, 40);
    set_error(0);
    if (!prev) return n ? f[0] : 0;
    for (int i = 0; i + 1 < n; i++) if (f[i] == prev) return f[i + 1];
    return 0;
}

USER int GetPriorityClipboardFormat(UINT *list, int n)
{
    if (!CountClipboardFormats()) return 0;
    for (int i = 0; i < n; i++) if (IsClipboardFormatAvailable(list[i])) return (int)list[i];
    return -1;
}

USER DWORD GetClipboardSequenceNumber(void) { ULONG v = 0; NtUserWbClipboard(WB_CB_SEQ, NULL, 0, NULL, 0, &v); return v; }
USER HWND GetClipboardOwner(void) { ULONG v = 0; NtUserWbClipboard(WB_CB_OWNER, NULL, 0, NULL, 0, &v); return hwnd_of(v); }
USER HWND GetOpenClipboardWindow(void) { ULONG v = 0; NtUserWbClipboard(WB_CB_OPENER, NULL, 0, NULL, 0, &v); return hwnd_of(v); }
USER BOOL AddClipboardFormatListener(HWND hwnd) { return win_valid(hwnd); }
USER BOOL RemoveClipboardFormatListener(HWND hwnd) { return win_valid(hwnd); }
USER HWND SetClipboardViewer(HWND hwnd) { (void)hwnd; return NULL; }
USER BOOL ChangeClipboardChain(HWND a, HWND b) { (void)a; (void)b; return TRUE; }

/* registered formats share the atom space of RegisterWindowMessage */
static struct { UINT id; WCHAR name[64]; } fmt_names[128];
static int nfmt;

USER UINT RegisterClipboardFormatW(LPCWSTR name)
{
    UINT id = RegisterWindowMessageW(name);
    if (!id) return 0;
    for (int i = 0; i < nfmt; i++) if (fmt_names[i].id == id) return id;
    if (nfmt < 128) {
        fmt_names[nfmt].id = id;
        for (int k = 0; k < 63 && name[k]; k++) fmt_names[nfmt].name[k] = name[k];
        nfmt++;
    }
    return id;
}

USER UINT RegisterClipboardFormatA(LPCSTR name)
{
    WCHAR *w = a_to_w(name);
    UINT r = w ? RegisterClipboardFormatW(w) : 0;
    free_conv(w, name);
    return r;
}

USER int GetClipboardFormatNameW(UINT id, LPWSTR buf, int cap)
{
    for (int i = 0; i < nfmt; i++) {
        if (fmt_names[i].id != id) continue;
        int n = 0;
        while (fmt_names[i].name[n] && n < cap - 1) { buf[n] = fmt_names[i].name[n]; n++; }
        if (cap > 0) buf[n] = 0;
        return n;
    }
    set_error(ERROR_INVALID_PARAMETER);
    return 0;
}

USER int GetClipboardFormatNameA(UINT id, LPSTR buf, int cap)
{
    WCHAR w[64];
    int n = GetClipboardFormatNameW(id, w, 64);
    if (!n || cap <= 0) return 0;
    int r = WideCharToMultiByte(0, 0, w, n, buf, cap - 1, NULL, NULL);
    buf[r] = 0;
    return r;
}

/* ================================================================ monitors */

#define MONITOR_PRIMARY ((HANDLE)(uintptr_t)0x10001)

typedef struct { DWORD cbSize; RECT rcMonitor, rcWork; DWORD dwFlags; WCHAR szDevice[32]; } MONITORINFOEXW;
typedef struct { DWORD cbSize; RECT rcMonitor, rcWork; DWORD dwFlags; char szDevice[32]; } MONITORINFOEXA;
typedef BOOL (*MONITORENUMPROC)(HANDLE, HDC, RECT *, LPARAM);

static void screen(wb_screen_info *si)
{
    memset(si, 0, sizeof *si);
    if (!NT_SUCCESS(NtUserWbGetScreenInfo(si)) || si->width <= 0) {
        si->width = GetSystemMetrics(0);
        si->height = GetSystemMetrics(1);
        si->refresh_mhz = 60000;
        si->scale = 1;
    }
}

USER HANDLE MonitorFromWindow(HWND hwnd, DWORD flags) { (void)hwnd; (void)flags; return MONITOR_PRIMARY; }
USER HANDLE MonitorFromPoint(POINT pt, DWORD flags)
{
    wb_screen_info si;
    screen(&si);
    if (flags == 0 /* MONITOR_DEFAULTTONULL */ && (pt.x < 0 || pt.y < 0 || pt.x >= si.width || pt.y >= si.height)) return NULL;
    return MONITOR_PRIMARY;
}
USER HANDLE MonitorFromRect(const RECT *r, DWORD flags)
{
    POINT c = { r ? (r->left + r->right) / 2 : 0, r ? (r->top + r->bottom) / 2 : 0 };
    return MonitorFromPoint(c, flags ? flags : 2);
}

USER BOOL GetMonitorInfoW(HANDLE mon, void *out)
{
    MONITORINFOEXW *mi = out;
    if (mon != MONITOR_PRIMARY || !mi || (mi->cbSize != 40 && mi->cbSize != sizeof *mi)) { set_error(ERROR_INVALID_PARAMETER); return FALSE; }
    wb_screen_info si;
    screen(&si);
    mi->rcMonitor = (RECT){ 0, 0, si.width, si.height };
    mi->rcWork = mi->rcMonitor;
    mi->dwFlags = 1;                                  /* MONITORINFOF_PRIMARY */
    if (mi->cbSize == sizeof *mi) {
        static const char dev[] = "\\\\.\\DISPLAY1";
        for (int i = 0; i < 32; i++) mi->szDevice[i] = i < (int)sizeof dev ? (WCHAR)dev[i] : 0;
    }
    return TRUE;
}

USER BOOL GetMonitorInfoA(HANDLE mon, void *out)
{
    MONITORINFOEXA *mi = out;
    if (!mi || (mi->cbSize != 40 && mi->cbSize != sizeof *mi)) { set_error(ERROR_INVALID_PARAMETER); return FALSE; }
    MONITORINFOEXW w;
    w.cbSize = sizeof w;
    if (!GetMonitorInfoW(mon, &w)) return FALSE;
    mi->rcMonitor = w.rcMonitor;
    mi->rcWork = w.rcWork;
    mi->dwFlags = w.dwFlags;
    if (mi->cbSize == sizeof *mi) for (int i = 0; i < 32; i++) mi->szDevice[i] = (char)w.szDevice[i];
    return TRUE;
}

USER BOOL EnumDisplayMonitors(HDC hdc, const RECT *clip, MONITORENUMPROC proc, LPARAM lp)
{
    wb_screen_info si;
    screen(&si);
    RECT r = { 0, 0, si.width, si.height };
    if (clip) {
        RECT x;
        if (!IntersectRect(&x, &r, clip)) return TRUE;
        r = x;
    }
    if (proc) proc(MONITOR_PRIMARY, hdc, &r, lp);
    return TRUE;
}

/* DEVMODEW (220 bytes) / DEVMODEA (156): only the display fields */
static BOOL fill_devmode(BYTE *dm, int wide, DWORD mode)
{
    if (mode != 0xFFFFFFFFu /* ENUM_CURRENT_SETTINGS */ && mode != 0xFFFFFFFEu /* ENUM_REGISTRY_SETTINGS */ && mode != 0) return FALSE;
    wb_screen_info si;
    screen(&si);
    int sh = wide ? 0 : -32;                          /* DEVMODEA has 32-byte names instead of 64 */
    int size = wide ? 220 : 156;
    memset(dm, 0, (size_t)size);
    static const char dev[] = "\\\\.\\DISPLAY1";
    for (int i = 0; i < (int)sizeof dev; i++) { if (wide) ((WCHAR *)dm)[i] = (WCHAR)dev[i]; else dm[i] = (BYTE)dev[i]; }
    *(WORD *)(dm + 64 + sh) = 0x0401;                 /* dmSpecVersion */
    *(WORD *)(dm + 68 + sh) = (WORD)size;             /* dmSize */
    *(DWORD *)(dm + 72 + sh) = 0x00040000 | 0x00080000 | 0x00100000 | 0x00400000 | 0x20;
    sh = wide ? 0 : -64;                              /* after dmFormName too */
    *(WORD *)(dm + 166 + sh) = 96;                    /* dmLogPixels */
    *(DWORD *)(dm + 168 + sh) = 32;                   /* dmBitsPerPel */
    *(DWORD *)(dm + 172 + sh) = (DWORD)si.width;
    *(DWORD *)(dm + 176 + sh) = (DWORD)si.height;
    *(DWORD *)(dm + 184 + sh) = (DWORD)((si.refresh_mhz + 500) / 1000);
    return TRUE;
}

USER BOOL EnumDisplaySettingsExW(LPCWSTR dev, DWORD mode, void *dm, DWORD flags) { (void)dev; (void)flags; return dm && fill_devmode(dm, 1, mode); }
USER BOOL EnumDisplaySettingsW(LPCWSTR dev, DWORD mode, void *dm) { return EnumDisplaySettingsExW(dev, mode, dm, 0); }
USER BOOL EnumDisplaySettingsExA(LPCSTR dev, DWORD mode, void *dm, DWORD flags) { (void)dev; (void)flags; return dm && fill_devmode(dm, 0, mode); }
USER BOOL EnumDisplaySettingsA(LPCSTR dev, DWORD mode, void *dm) { return EnumDisplaySettingsExA(dev, mode, dm, 0); }
USER LONG ChangeDisplaySettingsW(void *dm, DWORD flags) { (void)dm; (void)flags; return 0; }
USER LONG ChangeDisplaySettingsExW(LPCWSTR d, void *dm, HWND h, DWORD f, void *p) { (void)d; (void)dm; (void)h; (void)f; (void)p; return 0; }

typedef struct { DWORD cb; WCHAR DeviceName[32], DeviceString[128]; DWORD StateFlags; WCHAR DeviceID[128], DeviceKey[128]; } DISPLAY_DEVICEW;

USER BOOL EnumDisplayDevicesW(LPCWSTR device, DWORD i, DISPLAY_DEVICEW *dd, DWORD flags)
{
    (void)flags;
    if (i != 0 || !dd || dd->cb < sizeof(DWORD) + 64 * 2 + 4) return FALSE;
    wb_screen_info si;
    screen(&si);
    DWORD cb = dd->cb;
    memset(dd, 0, cb);
    dd->cb = cb;
    static const char dev[] = "\\\\.\\DISPLAY1";
    const char *name = device ? (si.name[0] ? si.name : "Monitor") : "WinBridge Wayland Display";
    if (device) {                                     /* the monitor attached to the adapter */
        static const char mon[] = "\\\\.\\DISPLAY1\\Monitor0";
        for (int k = 0; k < (int)sizeof mon; k++) dd->DeviceName[k] = (WCHAR)mon[k];
    } else for (int k = 0; k < (int)sizeof dev; k++) dd->DeviceName[k] = (WCHAR)dev[k];
    for (int k = 0; k < 127 && name[k]; k++) dd->DeviceString[k] = (WCHAR)(BYTE)name[k];
    dd->StateFlags = 0x1 | 0x4;                       /* ATTACHED_TO_DESKTOP | PRIMARY_DEVICE */
    return TRUE;
}

/* ================================================================ properties */

typedef struct { uint32_t hwnd; uintptr_t atom; WCHAR *name; HANDLE data; } prop;
static prop  *props;
static int    nprops, capprops;

static int prop_name_eq(const prop *p, LPCWSTR name)
{
    if (IS_INTRESOURCE(name)) return !p->name && p->atom == (uintptr_t)name;
    if (!p->name) return 0;
    const WCHAR *a = p->name, *b = name;
    while (*a && (*a | 0x20) == (*b | 0x20)) { a++; b++; }
    return !*a && !*b;
}

static prop *prop_find(HWND hwnd, LPCWSTR name)
{
    for (int i = 0; i < nprops; i++)
        if (props[i].hwnd == (uint32_t)(uintptr_t)hwnd && prop_name_eq(&props[i], name)) return &props[i];
    return NULL;
}

USER BOOL SetPropW(HWND hwnd, LPCWSTR name, HANDLE data)
{
    if (!win_valid(hwnd) || !name) { set_error(ERROR_INVALID_PARAMETER); return FALSE; }
    prop *p = prop_find(hwnd, name);
    if (p) { p->data = data; return TRUE; }
    if (nprops == capprops) {
        int nc = capprops ? capprops * 2 : 64;
        prop *n = u_malloc((size_t)nc * sizeof *n);
        if (!n) return FALSE;
        if (props) { memcpy(n, props, (size_t)nprops * sizeof *n); u_free(props); }
        props = n;
        capprops = nc;
    }
    p = &props[nprops];
    memset(p, 0, sizeof *p);
    p->hwnd = (uint32_t)(uintptr_t)hwnd;
    if (IS_INTRESOURCE(name)) p->atom = (uintptr_t)name;
    else {
        int n = wstrlen(name);
        p->name = u_malloc((size_t)(n + 1) * sizeof(WCHAR));
        if (!p->name) return FALSE;
        memcpy(p->name, name, (size_t)(n + 1) * sizeof(WCHAR));
    }
    p->data = data;
    nprops++;
    return TRUE;
}

USER HANDLE GetPropW(HWND hwnd, LPCWSTR name)
{
    prop *p = name ? prop_find(hwnd, name) : NULL;
    return p ? p->data : NULL;
}

USER HANDLE RemovePropW(HWND hwnd, LPCWSTR name)
{
    prop *p = name ? prop_find(hwnd, name) : NULL;
    if (!p) return NULL;
    HANDLE d = p->data;
    u_free(p->name);
    *p = props[--nprops];
    return d;
}

/* all properties of a destroyed window */
void props_destroy(HWND hwnd)
{
    for (int i = 0; i < nprops;) {
        if (props[i].hwnd == (uint32_t)(uintptr_t)hwnd) { u_free(props[i].name); props[i] = props[--nprops]; }
        else i++;
    }
}

USER BOOL SetPropA(HWND hwnd, LPCSTR name, HANDLE data)
{
    WCHAR *w = a_to_w(name);
    BOOL r = SetPropW(hwnd, w, data);
    free_conv(w, name);
    return r;
}

USER HANDLE GetPropA(HWND hwnd, LPCSTR name)
{
    WCHAR *w = a_to_w(name);
    HANDLE r = GetPropW(hwnd, w);
    free_conv(w, name);
    return r;
}

USER HANDLE RemovePropA(HWND hwnd, LPCSTR name)
{
    WCHAR *w = a_to_w(name);
    HANDLE r = RemovePropW(hwnd, w);
    free_conv(w, name);
    return r;
}

typedef BOOL (*PROPENUMPROCEXW)(HWND, LPWSTR, HANDLE, ULONG_PTR);

USER int EnumPropsExW(HWND hwnd, PROPENUMPROCEXW proc, LPARAM lp)
{
    int r = -1;
    for (int i = nprops - 1; i >= 0; i--) {
        if (i >= nprops || props[i].hwnd != (uint32_t)(uintptr_t)hwnd) continue;
        LPWSTR n = props[i].name ? props[i].name : (LPWSTR)props[i].atom;
        r = proc(hwnd, n, props[i].data, (ULONG_PTR)lp);
        if (!r) break;
    }
    return r;
}

/* ================================================================ hooks (this thread's) */

typedef LRESULT (*HOOKPROC)(int, WPARAM, LPARAM);
typedef struct { int used, id; HOOKPROC proc; DWORD tid; } hook;
static hook hooks[64];
#define HOOK_BASE 0x00300000u

USER HANDLE SetWindowsHookExW(int id, HOOKPROC proc, HINSTANCE mod, DWORD tid)
{
    (void)mod;
    if (!proc) { set_error(ERROR_INVALID_PARAMETER); return NULL; }
    for (int i = 0; i < 64; i++) {
        if (hooks[i].used) continue;
        hooks[i] = (hook){ 1, id, proc, tid ? tid : GetCurrentThreadId() };
        return (HANDLE)(uintptr_t)(HOOK_BASE + (unsigned)i * 4);
    }
    set_error(ERROR_NOT_ENOUGH_MEMORY);
    return NULL;
}

USER HANDLE SetWindowsHookExA(int id, HOOKPROC proc, HINSTANCE mod, DWORD tid) { return SetWindowsHookExW(id, proc, mod, tid); }

USER BOOL UnhookWindowsHookEx(HANDLE h)
{
    uintptr_t i = ((uintptr_t)h - HOOK_BASE) / 4;
    if ((uintptr_t)h < HOOK_BASE || i >= 64 || !hooks[i].used) { set_error(ERROR_INVALID_PARAMETER); return FALSE; }
    hooks[i].used = 0;
    return TRUE;
}

USER LRESULT CallNextHookEx(HANDLE h, int code, WPARAM wp, LPARAM lp)
{
    /* the next hook of the same kind after h */
    uintptr_t i = ((uintptr_t)h - HOOK_BASE) / 4;
    if ((uintptr_t)h < HOOK_BASE || i >= 64) return 0;
    int id = hooks[i].id;
    DWORD tid = GetCurrentThreadId();
    for (uintptr_t k = i + 1; k < 64; k++)
        if (hooks[k].used && hooks[k].id == id && hooks[k].tid == tid) return hooks[k].proc(code, wp, lp);
    return 0;
}

/* WH_GETMESSAGE (3): called by get_msg for each message returned */
void hooks_getmessage(MSG *m, int removed)
{
    DWORD tid = 0;
    for (int i = 0; i < 64; i++) {
        if (!hooks[i].used || hooks[i].id != 3) continue;
        if (!tid) tid = GetCurrentThreadId();
        if (hooks[i].tid != tid) continue;
        hooks[i].proc(0 /* HC_ACTION */, removed ? 1 : 0, (LPARAM)m);
        return;                                       /* the hook calls CallNextHookEx itself */
    }
}

/* ================================================================ layered windows */

typedef struct { BYTE BlendOp, BlendFlags, SourceConstantAlpha, AlphaFormat; } BLENDFUNCTION;

#define LWA_COLORKEY 1
#define LWA_ALPHA    2
#define ULW_COLORKEY 1
#define ULW_ALPHA    2
#define ULW_OPAQUE   4

static struct { uint32_t hwnd; COLORREF key; BYTE alpha; DWORD flags; } lwa[64];

USER BOOL SetLayeredWindowAttributes(HWND hwnd, COLORREF key, BYTE alpha, DWORD flags)
{
    if (!(GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & 0x00080000 /* WS_EX_LAYERED */)) { set_error(ERROR_INVALID_PARAMETER); return FALSE; }
    int slot = -1;
    for (int i = 0; i < 64; i++) {
        if (lwa[i].hwnd == (uint32_t)(uintptr_t)hwnd) { slot = i; break; }
        if (!lwa[i].hwnd || !win_valid(hwnd_of(lwa[i].hwnd))) { if (slot < 0) slot = i; }
    }
    if (slot >= 0) { lwa[slot].hwnd = (uint32_t)(uintptr_t)hwnd; lwa[slot].key = key; lwa[slot].alpha = alpha; lwa[slot].flags = flags; }
    NTSTATUS st = NtUserWbSetLayered(hwnd, WB_LAYERED_ON | (flags & (LWA_COLORKEY | LWA_ALPHA)), key, alpha);
    if (!NT_SUCCESS(st)) { set_nt_error(st); return FALSE; }
    return TRUE;
}

USER BOOL GetLayeredWindowAttributes(HWND hwnd, COLORREF *key, BYTE *alpha, DWORD *flags)
{
    for (int i = 0; i < 64; i++) {
        if (lwa[i].hwnd != (uint32_t)(uintptr_t)hwnd) continue;
        if (key) *key = lwa[i].key;
        if (alpha) *alpha = lwa[i].alpha;
        if (flags) *flags = lwa[i].flags;
        return TRUE;
    }
    return FALSE;
}

USER BOOL UpdateLayeredWindow(HWND hwnd, HDC dst, POINT *pt, SIZE *size, HDC src, POINT *spt, COLORREF key,
                              BLENDFUNCTION *blend, DWORD flags)
{
    (void)dst;
    if (!win_valid(hwnd)) { set_error(ERROR_INVALID_WINDOW_HANDLE); return FALSE; }
    if (pt || size) {
        RECT r;
        GetWindowRect(hwnd, &r);
        SetWindowPos(hwnd, NULL, pt ? pt->x : r.left, pt ? pt->y : r.top,
                     size ? size->cx : r.right - r.left, size ? size->cy : r.bottom - r.top,
                     SWP_NOZORDER | SWP_NOACTIVATE | (pt ? 0 : SWP_NOMOVE) | (size ? 0 : SWP_NOSIZE));
    }
    int alpha = (flags & ULW_ALPHA) && blend;
    ULONG lf = WB_LAYERED_ON | ((flags & ULW_COLORKEY) ? WB_LAYERED_KEY : 0) | (alpha ? WB_LAYERED_PIXEL : 0);
    NtUserWbSetLayered(hwnd, lf, key, 255);
    if (!src) return TRUE;
    int bw, bh, bstride;
    const BYTE *bits = WbGdiBitmapBits(GetCurrentObject(src, 7 /* OBJ_BITMAP */), &bw, &bh, &bstride);
    wb_surface_info si;
    if (!bits || !NT_SUCCESS(NtUserGetSurface(hwnd, &si)) || !si.surface) return TRUE;
    wb_surface *s = si.surface;
    int sx = spt ? spt->x : 0, sy = spt ? spt->y : 0;
    uint32_t ca = blend ? blend->SourceConstantAlpha : 255;
    int per_pixel = alpha && blend->AlphaFormat == 1 /* AC_SRC_ALPHA */;
    for (int y = 0; y < s->height; y++) {
        uint32_t *d = s->bits + (size_t)y * s->stride;
        int yy = sy + y;
        for (int x = 0; x < s->width; x++) {
            int xx = sx + x;
            uint32_t p = 0;
            if (yy >= 0 && yy < bh && xx >= 0 && xx < bw) p = *(const uint32_t *)(bits + (ptrdiff_t)yy * bstride + (size_t)xx * 4);
            if (!per_pixel) p = (p & 0xFFFFFF) | (alpha ? ca << 24 : 0xFF000000u);
            else if (ca != 255) {
                uint32_t a = ((p >> 24) * ca + 127) / 255, r = (((p >> 16) & 0xFF) * ca + 127) / 255,
                         g = (((p >> 8) & 0xFF) * ca + 127) / 255, b = ((p & 0xFF) * ca + 127) / 255;
                p = (a << 24) | (r << 16) | (g << 8) | b;
            }
            if (!alpha) p &= 0xFFFFFF;
            else if (!per_pixel) {                    /* constant alpha only: premultiply */
                uint32_t r = (((p >> 16) & 0xFF) * ca + 127) / 255, g = (((p >> 8) & 0xFF) * ca + 127) / 255, b = ((p & 0xFF) * ca + 127) / 255;
                p = (ca << 24) | (r << 16) | (g << 8) | b;
            }
            d[x] = p;
        }
    }
    s->dirty = (wb_rect){ 0, 0, s->width, s->height };
    NtUserFlushSurface(hwnd);
    return TRUE;
}

typedef struct {
    DWORD cbSize; HDC hdcDst; POINT *pptDst; SIZE *psize; HDC hdcSrc; POINT *pptSrc;
    COLORREF crKey; BLENDFUNCTION *pblend; DWORD dwFlags; const RECT *prcDirty;
} UPDATELAYEREDWINDOWINFO;

USER BOOL UpdateLayeredWindowIndirect(HWND hwnd, const UPDATELAYEREDWINDOWINFO *u)
{
    if (!u) return FALSE;
    return UpdateLayeredWindow(hwnd, u->hdcDst, u->pptDst, u->psize, u->hdcSrc, u->pptSrc, u->crKey, u->pblend, u->dwFlags);
}

/* ================================================================ placement, regions, flashing */

typedef struct { UINT length, flags, showCmd; POINT ptMinPosition, ptMaxPosition; RECT rcNormalPosition; } WINDOWPLACEMENT;

USER BOOL GetWindowPlacement(HWND hwnd, WINDOWPLACEMENT *wp)
{
    if (!wp || !win_valid(hwnd)) { set_error(ERROR_INVALID_PARAMETER); return FALSE; }
    wp->flags = 0;
    wp->showCmd = IsIconic(hwnd) ? SW_SHOWMINIMIZED : IsZoomed(hwnd) ? SW_SHOWMAXIMIZED : 1 /* SW_SHOWNORMAL */;
    wp->ptMinPosition = (POINT){ -1, -1 };
    wp->ptMaxPosition = (POINT){ -1, -1 };
    GetWindowRect(hwnd, &wp->rcNormalPosition);
    return TRUE;
}

USER BOOL SetWindowPlacement(HWND hwnd, const WINDOWPLACEMENT *wp)
{
    if (!wp || !win_valid(hwnd)) { set_error(ERROR_INVALID_PARAMETER); return FALSE; }
    const RECT *r = &wp->rcNormalPosition;
    SetWindowPos(hwnd, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
    if (wp->showCmd) ShowWindow(hwnd, (int)wp->showCmd);
    return TRUE;
}

USER int SetWindowRgn(HWND hwnd, HANDLE rgn, BOOL redraw)
{
    (void)redraw;                                     /* window shapes: not applied (the system owns rgn) */
    if (!win_valid(hwnd)) return 0;
    if (rgn) DeleteObject(rgn);
    return 1;
}

USER int GetWindowRgn(HWND hwnd, HANDLE rgn) { (void)hwnd; (void)rgn; return 0; /* ERROR: no region */ }
USER int GetWindowRgnBox(HWND hwnd, RECT *r) { (void)hwnd; (void)r; return 0; }
USER BOOL FlashWindow(HWND hwnd, BOOL invert) { (void)invert; return win_valid(hwnd) ? FALSE : FALSE; }
USER BOOL FlashWindowEx(void *fi) { (void)fi; return FALSE; }

/* ================================================================ menus (phase 7d) */

#define MENU_FAKE 0x00400000u
static unsigned menu_next = 1;

USER HMENU CreateMenu(void) { return (HMENU)(uintptr_t)(MENU_FAKE + (menu_next++ & 0xFFFF) * 4); }
USER HMENU CreatePopupMenu(void) { return CreateMenu(); }
USER BOOL  DestroyMenu(HMENU m) { (void)m; return TRUE; }
USER HMENU GetMenu(HWND hwnd) { (void)hwnd; return NULL; }
USER BOOL  SetMenu(HWND hwnd, HMENU m) { (void)m; return win_valid(hwnd); }
USER BOOL  DrawMenuBar(HWND hwnd) { return win_valid(hwnd); }
USER HMENU GetSystemMenu(HWND hwnd, BOOL revert) { (void)hwnd; (void)revert; return NULL; }
USER BOOL  AppendMenuW(HMENU m, UINT f, UINT_PTR id, LPCWSTR s) { (void)m; (void)f; (void)id; (void)s; return TRUE; }
USER BOOL  AppendMenuA(HMENU m, UINT f, UINT_PTR id, LPCSTR s) { (void)m; (void)f; (void)id; (void)s; return TRUE; }
USER BOOL  InsertMenuW(HMENU m, UINT pos, UINT f, UINT_PTR id, LPCWSTR s) { (void)m; (void)pos; (void)f; (void)id; (void)s; return TRUE; }
USER BOOL  InsertMenuItemW(HMENU m, UINT item, BOOL bypos, const void *mii) { (void)m; (void)item; (void)bypos; (void)mii; return TRUE; }
USER BOOL  ModifyMenuW(HMENU m, UINT pos, UINT f, UINT_PTR id, LPCWSTR s) { (void)m; (void)pos; (void)f; (void)id; (void)s; return TRUE; }
USER BOOL  RemoveMenu(HMENU m, UINT pos, UINT f) { (void)m; (void)pos; (void)f; return TRUE; }
USER BOOL  DeleteMenu(HMENU m, UINT pos, UINT f) { (void)m; (void)pos; (void)f; return TRUE; }
USER int   GetMenuItemCount(HMENU m) { (void)m; return 0; }
USER UINT  GetMenuItemID(HMENU m, int pos) { (void)m; (void)pos; return 0xFFFFFFFFu; }
USER DWORD CheckMenuItem(HMENU m, UINT id, UINT f) { (void)m; (void)id; (void)f; return 0xFFFFFFFFu; }
USER BOOL  EnableMenuItem(HMENU m, UINT id, UINT f) { (void)m; (void)id; (void)f; return -1; }
USER BOOL  SetMenuDefaultItem(HMENU m, UINT id, UINT bypos) { (void)m; (void)id; (void)bypos; return TRUE; }
USER BOOL  SetMenuItemInfoW(HMENU m, UINT id, BOOL bypos, const void *mii) { (void)m; (void)id; (void)bypos; (void)mii; return FALSE; }
USER BOOL  SetMenuItemInfoA(HMENU m, UINT id, BOOL bypos, const void *mii) { (void)m; (void)id; (void)bypos; (void)mii; return FALSE; }
USER BOOL  GetMenuItemInfoW(HMENU m, UINT id, BOOL bypos, void *mii) { (void)m; (void)id; (void)bypos; (void)mii; return FALSE; }
USER BOOL  SetMenuInfo(HMENU m, const void *mi) { (void)m; (void)mi; return TRUE; }
USER BOOL  TrackPopupMenuEx(HMENU m, UINT f, int x, int y, HWND hwnd, void *p) { (void)m; (void)f; (void)x; (void)y; (void)hwnd; (void)p; return 0; }
USER BOOL  TrackPopupMenu(HMENU m, UINT f, int x, int y, int r, HWND hwnd, const RECT *rc) { (void)r; (void)rc; return TrackPopupMenuEx(m, f, x, y, hwnd, NULL); }
USER BOOL  EndMenu(void) { return TRUE; }

/* ---- QueryDisplayConfig & co (CCD): not there yet. DXVK reads the monitor's
 * device path through them for its EDID and logs the error; nothing else
 * depends on them. */
#define ERROR_NOT_SUPPORTED_CCD 50
USER LONG GetDisplayConfigBufferSizes(uint32_t flags, uint32_t *npaths, uint32_t *nmodes)
{
    (void)flags;
    if (npaths) *npaths = 0;
    if (nmodes) *nmodes = 0;
    return ERROR_NOT_SUPPORTED_CCD;
}

USER LONG QueryDisplayConfig(uint32_t flags, uint32_t *npaths, void *paths, uint32_t *nmodes, void *modes, void *topology)
{
    (void)flags; (void)paths; (void)modes; (void)topology;
    if (npaths) *npaths = 0;
    if (nmodes) *nmodes = 0;
    return ERROR_NOT_SUPPORTED_CCD;
}

USER LONG DisplayConfigGetDeviceInfo(void *header)
{
    (void)header;
    return ERROR_NOT_SUPPORTED_CCD;
}

typedef struct { DWORD cb; char DeviceName[32], DeviceString[128]; DWORD StateFlags; char DeviceID[128], DeviceKey[128]; } DISPLAY_DEVICEA;

USER BOOL EnumDisplayDevicesA(LPCSTR device, DWORD i, DISPLAY_DEVICEA *dd, DWORD flags)
{
    if (!dd || dd->cb < sizeof(DWORD) + 32 + 128 + 4) return FALSE;
    WCHAR wdev[64];
    int k = 0;
    if (device) for (; k < 63 && device[k]; k++) wdev[k] = (WCHAR)(BYTE)device[k];
    wdev[k] = 0;
    DISPLAY_DEVICEW w;
    w.cb = sizeof w;
    if (!EnumDisplayDevicesW(device ? wdev : NULL, i, &w, flags)) return FALSE;
    DWORD cb = dd->cb;
    memset(dd, 0, cb);
    dd->cb = cb;
    for (k = 0; k < 31 && w.DeviceName[k]; k++) dd->DeviceName[k] = (char)w.DeviceName[k];
    for (k = 0; k < 127 && w.DeviceString[k]; k++) dd->DeviceString[k] = (char)w.DeviceString[k];
    dd->StateFlags = w.StateFlags;
    if (cb >= sizeof *dd) {
        for (k = 0; k < 127 && w.DeviceID[k]; k++) dd->DeviceID[k] = (char)w.DeviceID[k];
        for (k = 0; k < 127 && w.DeviceKey[k]; k++) dd->DeviceKey[k] = (char)w.DeviceKey[k];
    }
    return TRUE;
}
