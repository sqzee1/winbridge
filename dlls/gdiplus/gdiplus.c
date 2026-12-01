/* gdiplus.c - GDI+ flat API, the drawing subset (phase 9a).
 *
 * Graphics objects wrap an HDC and draw through gdi32: lines and
 * rectangle outlines with a solid pen. Coordinates are rounded to whole
 * pixels; anti-aliasing (SetSmoothingMode) is recorded but not applied.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "wb/minidll.h"

typedef int   GpStatus;
typedef float REAL;
typedef DWORD ARGB;

enum { Ok = 0, GenericError = 1, InvalidParameter = 2, OutOfMemory = 3, NotImplemented = 6,
       UnsupportedGdiplusVersion = 17 };

typedef struct { HANDLE hdc; int smoothing; } GpGraphics;
typedef struct { ARGB color; REAL width; HANDLE gdi; } GpPen;

typedef struct {
    uint32_t GdiplusVersion;
    void  *DebugEventCallback;
    BOOL   SuppressBackgroundThread, SuppressExternalCodecs;
} GdiplusStartupInput;

typedef struct { void *NotificationHook, *NotificationUnhook; } GdiplusStartupOutput;

IMPORT HANDLE CreatePen(int style, int width, DWORD color);
IMPORT HANDLE SelectObject(HANDLE hdc, HANDLE obj);
IMPORT BOOL   DeleteObject(HANDLE obj);
IMPORT BOOL   MoveToEx(HANDLE hdc, int x, int y, void *old);
IMPORT BOOL   LineTo(HANDLE hdc, int x, int y);
IMPORT BOOL   Polyline(HANDLE hdc, const void *pts, int n);

static int startups;

static int round_px(REAL v) { return (int)(v < 0 ? v - 0.5f : v + 0.5f); }

static HRESULT unused_hook(ULONG_PTR *token) { if (token) *token = 0; return S_OK; }
static void unused_unhook(ULONG_PTR token) { (void)token; }

EXPORT GpStatus GdiplusStartup(ULONG_PTR *token, const GdiplusStartupInput *in, GdiplusStartupOutput *out)
{
    if (!token || !in) return InvalidParameter;
    if (in->GdiplusVersion < 1 || in->GdiplusVersion > 3) return UnsupportedGdiplusVersion;
    if (in->SuppressBackgroundThread) {
        if (!out) return InvalidParameter;
        out->NotificationHook = (void *)unused_hook;
        out->NotificationUnhook = (void *)unused_unhook;
    }
    *token = (ULONG_PTR)++startups;
    return Ok;
}

EXPORT void GdiplusShutdown(ULONG_PTR token) { (void)token; }

EXPORT GpStatus GdipCreateFromHDC(HANDLE hdc, GpGraphics **out)
{
    if (!hdc || !out) return InvalidParameter;
    GpGraphics *g = heap_zalloc(sizeof *g);
    if (!g) return OutOfMemory;
    g->hdc = hdc;
    *out = g;
    return Ok;
}

EXPORT GpStatus GdipDeleteGraphics(GpGraphics *g)
{
    if (!g) return InvalidParameter;
    heap_free(g);
    return Ok;
}

EXPORT GpStatus GdipSetSmoothingMode(GpGraphics *g, int mode)
{
    if (!g) return InvalidParameter;
    g->smoothing = mode;
    return Ok;
}

EXPORT GpStatus GdipGetSmoothingMode(GpGraphics *g, int *mode)
{
    if (!g || !mode) return InvalidParameter;
    *mode = g->smoothing;
    return Ok;
}

EXPORT GpStatus GdipCreatePen1(ARGB color, REAL width, int unit, GpPen **out)
{
    (void)unit;
    if (!out || width < 0) return InvalidParameter;
    GpPen *p = heap_zalloc(sizeof *p);
    if (!p) return OutOfMemory;
    p->color = color;
    p->width = width;
    *out = p;
    return Ok;
}

EXPORT GpStatus GdipDeletePen(GpPen *p)
{
    if (!p) return InvalidParameter;
    if (p->gdi) DeleteObject(p->gdi);
    heap_free(p);
    return Ok;
}

/* a gdi32 pen for the GDI+ one: ARGB to COLORREF (0x00BBGGRR) */
static HANDLE gdi_pen(GpPen *p)
{
    if (!p->gdi) {
        DWORD rgb = ((p->color >> 16) & 0xFF) | (p->color & 0xFF00) | ((p->color & 0xFF) << 16);
        int w = round_px(p->width);
        p->gdi = CreatePen(0 /* PS_SOLID */, w < 1 ? 1 : w, rgb);
    }
    return p->gdi;
}


static GpStatus polyline(GpGraphics *g, GpPen *pen, const POINT *pts, int n)
{
    if (!g || !pen) return InvalidParameter;
    if (!(pen->color >> 24)) return Ok;                   /* fully transparent */
    HANDLE hp = gdi_pen(pen);
    if (!hp) return GenericError;
    HANDLE old = SelectObject(g->hdc, hp);
    BOOL ok = Polyline(g->hdc, pts, n);
    SelectObject(g->hdc, old);
    return ok ? Ok : GenericError;
}

EXPORT GpStatus GdipDrawLine(GpGraphics *g, GpPen *pen, REAL x1, REAL y1, REAL x2, REAL y2)
{
    POINT pts[2] = { { round_px(x1), round_px(y1) }, { round_px(x2), round_px(y2) } };
    return polyline(g, pen, pts, 2);
}

EXPORT GpStatus GdipDrawLineI(GpGraphics *g, GpPen *pen, int x1, int y1, int x2, int y2)
{
    POINT pts[2] = { { x1, y1 }, { x2, y2 } };
    return polyline(g, pen, pts, 2);
}

EXPORT GpStatus GdipDrawRectangle(GpGraphics *g, GpPen *pen, REAL x, REAL y, REAL w, REAL h)
{
    if (w < 0 || h < 0) return InvalidParameter;
    int l = round_px(x), t = round_px(y), r = round_px(x + w), b = round_px(y + h);
    POINT pts[5] = { { l, t }, { r, t }, { r, b }, { l, b }, { l, t } };
    return polyline(g, pen, pts, 5);
}

EXPORT GpStatus GdipDrawRectangleI(GpGraphics *g, GpPen *pen, int x, int y, int w, int h)
{
    if (w < 0 || h < 0) return InvalidParameter;
    POINT pts[5] = { { x, y }, { x + w, y }, { x + w, y + h }, { x, y + h }, { x, y } };
    return polyline(g, pen, pts, 5);
}
