/* uxtheme.c - visual styles. WinBridge has no theme engine: themes are
 * reported inactive, so frameworks (Qt's windowsvista style, common
 * controls) fall back to classic drawing through user32/gdi32.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "wb/ntdllapi.h"
#include "wb/usertypes.h"

#define UXT __attribute__((used))
typedef LONG HRESULT;
#define S_OK          0
#define E_FAIL        ((HRESULT)0x80004005)
#define E_HANDLE      ((HRESULT)0x80070006)
#define E_INVALIDARG  ((HRESULT)0x80070057)
typedef HANDLE HTHEME;

void *memset(void *d, int c, size_t n) { uint8_t *p = d; while (n--) *p++ = (uint8_t)c; return d; }

int __stdcall DllMainCRTStartup(void *module, DWORD reason, void *reserved) { (void)module; (void)reason; (void)reserved; return 1; }

UXT BOOL    IsThemeActive(void) { return FALSE; }
UXT BOOL    IsAppThemed(void) { return FALSE; }
UXT BOOL    IsCompositionActive(void) { return TRUE; }
UXT DWORD   GetThemeAppProperties(void) { return 0; }
UXT void    SetThemeAppProperties(DWORD f) { (void)f; }
UXT HTHEME  OpenThemeData(HWND hwnd, LPCWSTR cls) { (void)hwnd; (void)cls; return NULL; }
UXT HTHEME  OpenThemeDataEx(HWND hwnd, LPCWSTR cls, DWORD f) { (void)hwnd; (void)cls; (void)f; return NULL; }
UXT HTHEME  OpenThemeDataForDpi(HWND hwnd, LPCWSTR cls, UINT dpi) { (void)hwnd; (void)cls; (void)dpi; return NULL; }
UXT HTHEME  GetWindowTheme(HWND hwnd) { (void)hwnd; return NULL; }
UXT HRESULT CloseThemeData(HTHEME t) { (void)t; return S_OK; }
UXT HRESULT SetWindowTheme(HWND hwnd, LPCWSTR app, LPCWSTR ids) { (void)hwnd; (void)app; (void)ids; return S_OK; }
UXT HRESULT EnableThemeDialogTexture(HWND hwnd, DWORD f) { (void)hwnd; (void)f; return S_OK; }
UXT BOOL    IsThemeDialogTextureEnabled(HWND hwnd) { (void)hwnd; return FALSE; }

UXT HRESULT GetCurrentThemeName(LPWSTR name, int nn, LPWSTR color, int nc, LPWSTR size, int ns)
{
    if (name && nn) name[0] = 0;
    if (color && nc) color[0] = 0;
    if (size && ns) size[0] = 0;
    return E_FAIL;
}

UXT BOOL    IsThemePartDefined(HTHEME t, int part, int state) { (void)t; (void)part; (void)state; return FALSE; }
UXT BOOL    IsThemeBackgroundPartiallyTransparent(HTHEME t, int part, int state) { (void)t; (void)part; (void)state; return FALSE; }
UXT HRESULT DrawThemeBackground(HTHEME t, HDC dc, int part, int state, const RECT *r, const RECT *clip) { (void)t; (void)dc; (void)part; (void)state; (void)r; (void)clip; return E_HANDLE; }
UXT HRESULT DrawThemeBackgroundEx(HTHEME t, HDC dc, int part, int state, const RECT *r, const void *o) { (void)t; (void)dc; (void)part; (void)state; (void)r; (void)o; return E_HANDLE; }
UXT HRESULT DrawThemeParentBackground(HWND hwnd, HDC dc, const RECT *r) { (void)hwnd; (void)dc; (void)r; return S_OK; }
UXT HRESULT DrawThemeText(HTHEME t, HDC dc, int part, int state, LPCWSTR s, int n, DWORD f, DWORD f2, const RECT *r) { (void)t; (void)dc; (void)part; (void)state; (void)s; (void)n; (void)f; (void)f2; (void)r; return E_HANDLE; }
UXT HRESULT DrawThemeEdge(HTHEME t, HDC dc, int part, int state, const RECT *r, UINT e, UINT f, RECT *c) { (void)t; (void)dc; (void)part; (void)state; (void)r; (void)e; (void)f; (void)c; return E_HANDLE; }
UXT HRESULT GetThemePartSize(HTHEME t, HDC dc, int part, int state, const RECT *r, int sz, SIZE *out) { (void)t; (void)dc; (void)part; (void)state; (void)r; (void)sz; (void)out; return E_HANDLE; }
UXT HRESULT GetThemeBackgroundContentRect(HTHEME t, HDC dc, int part, int state, const RECT *b, RECT *out) { (void)t; (void)dc; (void)part; (void)state; (void)b; (void)out; return E_HANDLE; }
UXT HRESULT GetThemeColor(HTHEME t, int part, int state, int prop, COLORREF *c) { (void)t; (void)part; (void)state; (void)prop; (void)c; return E_HANDLE; }
UXT HRESULT GetThemeMargins(HTHEME t, HDC dc, int part, int state, int prop, const RECT *r, void *m) { (void)t; (void)dc; (void)part; (void)state; (void)prop; (void)r; (void)m; return E_HANDLE; }
UXT HRESULT GetThemeInt(HTHEME t, int part, int state, int prop, int *v) { (void)t; (void)part; (void)state; (void)prop; (void)v; return E_HANDLE; }
UXT HRESULT GetThemeBool(HTHEME t, int part, int state, int prop, BOOL *v) { (void)t; (void)part; (void)state; (void)prop; (void)v; return E_HANDLE; }
UXT HRESULT GetThemeEnumValue(HTHEME t, int part, int state, int prop, int *v) { (void)t; (void)part; (void)state; (void)prop; (void)v; return E_HANDLE; }
UXT HRESULT GetThemePosition(HTHEME t, int part, int state, int prop, POINT *v) { (void)t; (void)part; (void)state; (void)prop; (void)v; return E_HANDLE; }
UXT HRESULT GetThemeTextExtent(HTHEME t, HDC dc, int part, int state, LPCWSTR s, int n, DWORD f, const RECT *b, RECT *out) { (void)t; (void)dc; (void)part; (void)state; (void)s; (void)n; (void)f; (void)b; (void)out; return E_HANDLE; }
UXT HRESULT GetThemeBackgroundRegion(HTHEME t, HDC dc, int part, int state, const RECT *r, HANDLE *out) { (void)t; (void)dc; (void)part; (void)state; (void)r; if (out) *out = NULL; return E_HANDLE; }
UXT HRESULT GetThemePropertyOrigin(HTHEME t, int part, int state, int prop, int *origin) { (void)t; (void)part; (void)state; (void)prop; if (origin) *origin = 4 /* PO_NOTFOUND */; return E_HANDLE; }
UXT HRESULT GetThemeTransitionDuration(HTHEME t, int part, int from, int to, int prop, DWORD *ms) { (void)t; (void)part; (void)from; (void)to; (void)prop; if (ms) *ms = 0; return E_HANDLE; }
UXT COLORREF GetThemeSysColor(HTHEME t, int id) { (void)t; (void)id; return 0; }
UXT int     GetThemeSysSize(HTHEME t, int id) { (void)t; (void)id; return 0; }

/* the UI font: Segoe UI 9 pt at 96 DPI (fontconfig maps it to the system sans) */
UXT HRESULT GetThemeSysFont(HTHEME t, int id, LOGFONTW *lf)
{
    (void)t; (void)id;
    if (!lf) return E_INVALIDARG;
    memset(lf, 0, sizeof *lf);
    lf->lfHeight = -12;
    lf->lfWeight = 400;
    lf->lfCharSet = 1;                                 /* DEFAULT_CHARSET */
    lf->lfQuality = 5;                                 /* CLEARTYPE_QUALITY */
    static const char face[] = "Segoe UI";
    for (int i = 0; face[i]; i++) lf->lfFaceName[i] = (WCHAR)face[i];
    return S_OK;
}

UXT HRESULT BufferedPaintInit(void) { return S_OK; }
UXT HRESULT BufferedPaintUnInit(void) { return S_OK; }
UXT HANDLE  BeginBufferedPaint(HDC dc, const RECT *r, int fmt, void *p, HDC *out) { (void)dc; (void)r; (void)fmt; (void)p; if (out) *out = NULL; return NULL; }
UXT HRESULT EndBufferedPaint(HANDLE h, BOOL upd) { (void)h; (void)upd; return E_HANDLE; }
UXT HRESULT BufferedPaintSetAlpha(HANDLE h, const RECT *r, BYTE a) { (void)h; (void)r; (void)a; return E_HANDLE; }
UXT HRESULT BufferedPaintClear(HANDLE h, const RECT *r) { (void)h; (void)r; return E_HANDLE; }

/* no theme handle is ever handed out, so there is nothing to draw with */
UXT HRESULT DrawThemeTextEx(HTHEME t, HDC dc, int part, int state, LPCWSTR s, int n, DWORD f, RECT *r, const void *o) { (void)t; (void)dc; (void)part; (void)state; (void)s; (void)n; (void)f; (void)r; (void)o; return E_HANDLE; }
UXT HRESULT SetWindowThemeAttribute(HWND hwnd, int type, PVOID attr, DWORD size) { (void)hwnd; (void)type; (void)attr; (void)size; return S_OK; }
