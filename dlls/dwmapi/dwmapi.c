/* dwmapi.c - Desktop Window Manager API. The Wayland compositor is our
 * DWM: composition is always on, frames are drawn by it (or by the app
 * when it takes the whole window, see user32 frame_check), and the
 * attributes that only change Windows chrome are accepted and ignored.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "wb/ntdllapi.h"
#include "wb/usertypes.h"

#define DWM __attribute__((used))
typedef LONG HRESULT;
#define S_OK          0
#define E_INVALIDARG  ((HRESULT)0x80070057)
#define E_NOTIMPL     ((HRESULT)0x80004001)

__declspec(dllimport) BOOL GetWindowRect(HWND, RECT *);
__declspec(dllimport) BOOL IsWindow(HWND);

void *memset(void *d, int c, size_t n) { uint8_t *p = d; while (n--) *p++ = (uint8_t)c; return d; }

int __stdcall DllMainCRTStartup(void *module, DWORD reason, void *reserved) { (void)module; (void)reason; (void)reserved; return 1; }

typedef struct { int left, right, top, bottom; } MARGINS;

DWM HRESULT DwmIsCompositionEnabled(BOOL *on) { if (!on) return E_INVALIDARG; *on = TRUE; return S_OK; }
DWM HRESULT DwmEnableComposition(UINT action) { (void)action; return S_OK; }
DWM HRESULT DwmExtendFrameIntoClientArea(HWND hwnd, const MARGINS *m) { return IsWindow(hwnd) && m ? S_OK : E_INVALIDARG; }
DWM HRESULT DwmEnableBlurBehindWindow(HWND hwnd, const void *bb) { (void)bb; return IsWindow(hwnd) ? S_OK : E_INVALIDARG; }

DWM BOOL DwmDefWindowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, LRESULT *r)
{
    (void)hwnd; (void)msg; (void)wp; (void)lp;
    if (r) *r = 0;
    return FALSE;
}

DWM HRESULT DwmFlush(void) { return S_OK; }

DWM HRESULT DwmSetWindowAttribute(HWND hwnd, DWORD attr, const void *v, DWORD size)
{
    (void)attr; (void)v; (void)size;
    return IsWindow(hwnd) ? S_OK : E_INVALIDARG;
}

#define DWMWA_NCRENDERING_ENABLED     1
#define DWMWA_EXTENDED_FRAME_BOUNDS   9
#define DWMWA_CLOAKED                 14

DWM HRESULT DwmGetWindowAttribute(HWND hwnd, DWORD attr, void *v, DWORD size)
{
    if (!IsWindow(hwnd) || !v) return E_INVALIDARG;
    switch (attr) {
    case DWMWA_EXTENDED_FRAME_BOUNDS:
        if (size < sizeof(RECT)) return E_INVALIDARG;
        GetWindowRect(hwnd, v);
        return S_OK;
    case DWMWA_NCRENDERING_ENABLED:
    case DWMWA_CLOAKED:
        if (size < sizeof(DWORD)) return E_INVALIDARG;
        *(DWORD *)v = attr == DWMWA_NCRENDERING_ENABLED;
        return S_OK;
    }
    memset(v, 0, size);
    return S_OK;
}

DWM HRESULT DwmGetColorizationColor(DWORD *color, BOOL *opaque)
{
    if (!color || !opaque) return E_INVALIDARG;
    *color = 0xC40078D7;
    *opaque = FALSE;
    return S_OK;
}

DWM HRESULT DwmGetCompositionTimingInfo(HWND hwnd, void *info) { (void)hwnd; (void)info; return E_NOTIMPL; }
DWM HRESULT DwmInvalidateIconicBitmaps(HWND hwnd) { (void)hwnd; return S_OK; }
DWM HRESULT DwmSetIconicThumbnail(HWND hwnd, HANDLE bmp, DWORD f) { (void)hwnd; (void)bmp; (void)f; return S_OK; }
DWM HRESULT DwmSetIconicLivePreviewBitmap(HWND hwnd, HANDLE bmp, POINT *p, DWORD f) { (void)hwnd; (void)bmp; (void)p; (void)f; return S_OK; }
