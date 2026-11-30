/* objects.c - GDI handle table, stock objects, pens, brushes, fonts,
 * regions, DCs and their state.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "gdi.h"

#define MAX_OBJECTS 65535

static gdiobj *table[MAX_OBJECTS + 1];
static RTL_CRITICAL_SECTION cs;
static int cs_ready;
static uint32_t hint = 1;

/* ---------------- crt ---------------- */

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
void *gdi_malloc(size_t n) { return RtlAllocateHeap(heap(), HEAP_ZERO_MEMORY, n ? n : 1); }
void  gdi_free(void *p)    { if (p) RtlFreeHeap(heap(), 0, p); }

void gdi_lock(void)   { RtlEnterCriticalSection(&cs); }
void gdi_unlock(void) { RtlLeaveCriticalSection(&cs); }

/* handle = type << 16 | index: the type is visible in the value, like Windows */
HANDLE gdi_alloc(gdiobj *o)
{
    gdi_lock();
    for (uint32_t k = 0; k < MAX_OBJECTS; k++) {
        uint32_t i = 1 + (hint - 1 + k) % MAX_OBJECTS;
        if (table[i]) continue;
        table[i] = o;
        hint = i + 1;
        o->handle = (HANDLE)(uintptr_t)(((uint32_t)o->type << 16) | i);
        gdi_unlock();
        return o->handle;
    }
    gdi_unlock();
    return NULL;
}

gdiobj *gdi_get(HANDLE h, int type)
{
    uintptr_t v = (uintptr_t)h;
    uint32_t i = v & 0xFFFF;
    if (!i || (v >> 32)) return NULL;
    gdiobj *o = table[i];
    if (!o || o->handle != h) return NULL;
    if (type == OBJ_DC) return o->type == OBJ_DC || o->type == OBJ_MEMDC ? o : NULL;
    return !type || o->type == type ? o : NULL;
}

static void release_handle(gdiobj *o)
{
    gdi_lock();
    table[(uintptr_t)o->handle & 0xFFFF] = NULL;
    gdi_unlock();
    gdi_free(o);
}

/* ---------------- stock objects ---------------- */

enum { WHITE_BRUSH = 0, LTGRAY_BRUSH, GRAY_BRUSH, DKGRAY_BRUSH, BLACK_BRUSH, NULL_BRUSH, WHITE_PEN, BLACK_PEN, NULL_PEN,
       OEM_FIXED_FONT = 10, ANSI_FIXED_FONT, ANSI_VAR_FONT, SYSTEM_FONT, DEVICE_DEFAULT_FONT, DEFAULT_PALETTE,
       SYSTEM_FIXED_FONT, DEFAULT_GUI_FONT, DC_BRUSH, DC_PEN, STOCK_LAST = 19 };

static gdiobj *stock[STOCK_LAST + 1];
static gdiobj *default_bitmap;

static gdiobj *make(int type)
{
    gdiobj *o = gdi_malloc(sizeof *o);
    if (o) o->type = type;
    return o;
}

static void font_req_from_lf(gdiobj *f)
{
    LOGFONTW *lf = &f->u.font.lf;
    wb_font_req *r = &f->u.font.req;
    memset(r, 0, sizeof *r);
    r->height = lf->lfHeight;
    r->weight = lf->lfWeight ? (int)lf->lfWeight : 400;
    r->italic = lf->lfItalic != 0;
    r->fixed = (lf->lfPitchAndFamily & 3) == 1 /* FIXED_PITCH */ || (lf->lfPitchAndFamily & 0xF0) == 0x30 /* FF_MODERN */;
    WideCharToMultiByte(65001, 0, lf->lfFaceName, -1, r->face, sizeof r->face, NULL, NULL);
    r->face[sizeof r->face - 1] = 0;
    f->u.font.have_metrics = 0;
}

static gdiobj *stock_font(LONG height, int fixed, const char *face)
{
    gdiobj *f = make(OBJ_FONT);
    f->u.font.lf.lfHeight = height;
    f->u.font.lf.lfWeight = 400;
    f->u.font.lf.lfPitchAndFamily = fixed ? 1 : 2;
    for (int i = 0; face[i] && i < 31; i++) f->u.font.lf.lfFaceName[i] = (WCHAR)face[i];
    font_req_from_lf(f);
    return f;
}

static void init_stock(void)
{
    static const COLORREF brushes[5] = { 0xFFFFFF, 0xC0C0C0, 0x808080, 0x404040, 0x000000 };
    for (int i = 0; i < 5; i++) { stock[i] = make(OBJ_BRUSH); stock[i]->u.brush.color = brushes[i]; }
    stock[NULL_BRUSH] = make(OBJ_BRUSH); stock[NULL_BRUSH]->u.brush.style = 1;       /* BS_NULL */
    stock[WHITE_PEN] = make(OBJ_PEN); stock[WHITE_PEN]->u.pen.color = 0xFFFFFF; stock[WHITE_PEN]->u.pen.width = 1;
    stock[BLACK_PEN] = make(OBJ_PEN); stock[BLACK_PEN]->u.pen.width = 1;
    stock[NULL_PEN] = make(OBJ_PEN); stock[NULL_PEN]->u.pen.style = 5;               /* PS_NULL */
    stock[OEM_FIXED_FONT] = stock_font(16, 1, "Terminal");
    stock[ANSI_FIXED_FONT] = stock_font(-13, 1, "Courier New");
    stock[ANSI_VAR_FONT] = stock_font(-13, 0, "MS Sans Serif");
    stock[SYSTEM_FONT] = stock_font(16, 0, "System");
    stock[DEVICE_DEFAULT_FONT] = stock_font(16, 0, "System");
    stock[SYSTEM_FIXED_FONT] = stock_font(16, 1, "Fixedsys");
    stock[DEFAULT_GUI_FONT] = stock_font(-11, 0, "MS Shell Dlg");
    stock[DC_BRUSH] = make(OBJ_BRUSH); stock[DC_BRUSH]->u.brush.color = 0xFFFFFF;
    stock[DC_PEN] = make(OBJ_PEN); stock[DC_PEN]->u.pen.width = 1;
    for (int i = 0; i <= STOCK_LAST; i++) if (stock[i]) { stock[i]->stock = 1; gdi_alloc(stock[i]); }
    default_bitmap = make(OBJ_BITMAP);                 /* 1x1, what a fresh memory DC holds */
    default_bitmap->stock = 1;
    default_bitmap->u.bitmap.w = default_bitmap->u.bitmap.h = 1;
    default_bitmap->u.bitmap.bpp = 32;
    default_bitmap->u.bitmap.stride_bytes = 4;
    default_bitmap->u.bitmap.bits = gdi_malloc(4);
    gdi_alloc(default_bitmap);
}

gdiobj *gdi_stock(int index) { return index >= 0 && index <= STOCK_LAST ? stock[index] : NULL; }

GDI HGDIOBJ GetStockObject(int index)
{
    gdiobj *o = gdi_stock(index);
    return o ? o->handle : NULL;
}

int __stdcall DllMainCRTStartup(void *module, DWORD reason, void *reserved)
{
    (void)module; (void)reserved;
    if (reason == 1 && !cs_ready) {
        RtlInitializeCriticalSection(&cs);
        cs_ready = 1;
        init_stock();
    }
    return 1;
}

/* ---------------- pens, brushes, fonts ---------------- */

GDI HPEN CreatePen(int style, int width, COLORREF color)
{
    gdiobj *o = make(OBJ_PEN);
    if (!o) return NULL;
    o->u.pen.style = (UINT)style & 0xF;
    o->u.pen.width = width < 1 ? 1 : width;
    o->u.pen.color = color & 0xFFFFFF;
    return gdi_alloc(o);
}

GDI HPEN CreatePenIndirect(const LOGPEN *lp)
{
    return lp ? CreatePen((int)lp->lopnStyle, lp->lopnWidth.x, lp->lopnColor) : NULL;
}

GDI HPEN ExtCreatePen(DWORD style, DWORD width, const LOGBRUSH *lb, DWORD n, const DWORD *styles)
{
    (void)n; (void)styles;
    return CreatePen((int)(style & 0xF), (int)width, lb ? lb->lbColor : 0);
}

GDI HBRUSH CreateSolidBrush(COLORREF color)
{
    gdiobj *o = make(OBJ_BRUSH);
    if (!o) return NULL;
    o->u.brush.color = color & 0xFFFFFF;
    return gdi_alloc(o);
}

GDI HBRUSH CreateHatchBrush(int hatch, COLORREF color)
{
    (void)hatch;                       /* hatching: drawn solid for now */
    return CreateSolidBrush(color);
}

GDI HBRUSH CreateBrushIndirect(const LOGBRUSH *lb)
{
    if (!lb) return NULL;
    if (lb->lbStyle == 1) return GetStockObject(NULL_BRUSH);
    return CreateSolidBrush(lb->lbColor);
}

GDI HFONT CreateFontIndirectW(const LOGFONTW *lf)
{
    if (!lf) return NULL;
    gdiobj *o = make(OBJ_FONT);
    if (!o) return NULL;
    o->u.font.lf = *lf;
    font_req_from_lf(o);
    return gdi_alloc(o);
}

GDI HFONT CreateFontIndirectA(const LOGFONTA *lf)
{
    if (!lf) return NULL;
    LOGFONTW w;
    memcpy(&w, lf, 28);
    memset(w.lfFaceName, 0, sizeof w.lfFaceName);
    MultiByteToWideChar(0, 0, lf->lfFaceName, -1, w.lfFaceName, 32);
    w.lfFaceName[31] = 0;
    return CreateFontIndirectW(&w);
}

GDI HFONT CreateFontW(int h, int w, int esc, int orient, int weight, DWORD italic, DWORD underline, DWORD strike,
                      DWORD charset, DWORD outprec, DWORD clipprec, DWORD quality, DWORD pitch, LPCWSTR face)
{
    LOGFONTW lf;
    memset(&lf, 0, sizeof lf);
    lf.lfHeight = h; lf.lfWidth = w; lf.lfEscapement = esc; lf.lfOrientation = orient; lf.lfWeight = weight;
    lf.lfItalic = (BYTE)italic; lf.lfUnderline = (BYTE)underline; lf.lfStrikeOut = (BYTE)strike;
    lf.lfCharSet = (BYTE)charset; lf.lfOutPrecision = (BYTE)outprec; lf.lfClipPrecision = (BYTE)clipprec;
    lf.lfQuality = (BYTE)quality; lf.lfPitchAndFamily = (BYTE)pitch;
    for (int i = 0; face && face[i] && i < 31; i++) lf.lfFaceName[i] = face[i];
    return CreateFontIndirectW(&lf);
}

GDI HFONT CreateFontA(int h, int w, int esc, int orient, int weight, DWORD italic, DWORD underline, DWORD strike,
                      DWORD charset, DWORD outprec, DWORD clipprec, DWORD quality, DWORD pitch, LPCSTR face)
{
    WCHAR wf[32] = { 0 };
    if (face) MultiByteToWideChar(0, 0, face, -1, wf, 32);
    wf[31] = 0;
    return CreateFontW(h, w, esc, orient, weight, italic, underline, strike, charset, outprec, clipprec, quality, pitch, wf);
}

/* ---------------- regions (rectangles only for now) ---------------- */

GDI HRGN CreateRectRgn(int l, int t, int r, int b)
{
    gdiobj *o = make(OBJ_REGION);
    if (!o) return NULL;
    o->u.rgn.r = (RECT){ l < r ? l : r, t < b ? t : b, l < r ? r : l, t < b ? b : t };
    return gdi_alloc(o);
}

GDI HRGN CreateRectRgnIndirect(const RECT *r) { return r ? CreateRectRgn(r->left, r->top, r->right, r->bottom) : NULL; }

GDI BOOL SetRectRgn(HRGN h, int l, int t, int r, int b)
{
    gdiobj *o = gdi_get(h, OBJ_REGION);
    if (!o) return FALSE;
    o->u.rgn.r = (RECT){ l, t, r, b };
    return TRUE;
}

GDI int GetRgnBox(HRGN h, RECT *r)
{
    gdiobj *o = gdi_get(h, OBJ_REGION);
    if (!o || !r) return 0;
    *r = o->u.rgn.r;
    return rect_empty(r) ? 1 /* NULLREGION */ : 2 /* SIMPLEREGION */;
}

/* ---------------- generic object calls ---------------- */

GDI DWORD GetObjectType(HGDIOBJ h)
{
    gdiobj *o = gdi_get(h, 0);
    if (!o) { SetLastError(6); return 0; }
    return (DWORD)o->type;
}

GDI BOOL DeleteObject(HGDIOBJ h)
{
    gdiobj *o = gdi_get(h, 0);
    if (!o || o->type == OBJ_DC || o->type == OBJ_MEMDC) return FALSE;
    if (o->stock) return TRUE;
    if (o->type == OBJ_BITMAP) {
        if (o->selected) return FALSE;                 /* selected in a DC: Windows refuses */
        if (o->u.bitmap.owns) {
            if (o->u.bitmap.dib) { PVOID b = o->u.bitmap.bits; SIZE_T s = 0; NtFreeVirtualMemory(NtCurrentProcess(), &b, &s, MEM_RELEASE); }
            else gdi_free(o->u.bitmap.bits);
        }
    }
    release_handle(o);
    return TRUE;
}

GDI int GetObjectW(HGDIOBJ h, int size, LPVOID out)
{
    gdiobj *o = gdi_get(h, 0);
    if (!o) return 0;
    switch (o->type) {
    case OBJ_PEN: {
        LOGPEN lp = { o->u.pen.style, { o->u.pen.width, 0 }, o->u.pen.color };
        if (!out) return sizeof lp;
        if (size < (int)sizeof lp) return 0;
        memcpy(out, &lp, sizeof lp);
        return sizeof lp;
    }
    case OBJ_BRUSH: {
        LOGBRUSH lb = { o->u.brush.style, o->u.brush.color, 0 };
        if (!out) return sizeof lb;
        if (size < (int)sizeof lb) return 0;
        memcpy(out, &lb, sizeof lb);
        return sizeof lb;
    }
    case OBJ_FONT:
        if (!out) return sizeof(LOGFONTW);
        if (size < (int)sizeof(LOGFONTW)) return 0;
        memcpy(out, &o->u.font.lf, sizeof(LOGFONTW));
        return sizeof(LOGFONTW);
    case OBJ_BITMAP: {
        BITMAP bm = { 0, o->u.bitmap.w, o->u.bitmap.h, o->u.bitmap.stride_bytes, 1, (WORD)o->u.bitmap.bpp,
                      o->u.bitmap.dib ? o->u.bitmap.bits : NULL };
        if (!out) return sizeof bm;
        if (size < (int)sizeof bm) return 0;
        memcpy(out, &bm, sizeof bm);
        return sizeof bm;
    }
    default:
        return 0;
    }
}

GDI int GetObjectA(HGDIOBJ h, int size, LPVOID out)
{
    gdiobj *o = gdi_get(h, 0);
    if (o && o->type == OBJ_FONT) {
        if (!out) return sizeof(LOGFONTA);
        if (size < (int)sizeof(LOGFONTA)) return 0;
        LOGFONTA *a = out;
        memcpy(a, &o->u.font.lf, 28);
        WideCharToMultiByte(0, 0, o->u.font.lf.lfFaceName, -1, a->lfFaceName, 32, NULL, NULL);
        a->lfFaceName[31] = 0;
        return sizeof(LOGFONTA);
    }
    return GetObjectW(h, size, out);
}

/* ---------------- DCs ---------------- */

static void dc_defaults(gdiobj *dc)
{
    dcstate *s = &dc->u.dc.st;
    memset(s, 0, sizeof *s);
    s->pen = stock[BLACK_PEN];
    s->brush = stock[WHITE_BRUSH];
    s->font = stock[SYSTEM_FONT];
    s->bitmap = dc->u.dc.memory ? default_bitmap : NULL;
    s->text_color = 0;
    s->bk_color = 0xFFFFFF;
    s->bk_mode = OPAQUE;
    s->rop2 = 13;                                     /* R2_COPYPEN */
    s->map_mode = 1;                                  /* MM_TEXT */
}

HDC WbGdiGetDC(HWND hwnd, const RECT *paint)
{
    gdiobj *o = make(OBJ_DC);
    if (!o) return NULL;
    o->u.dc.hwnd = hwnd;
    if (hwnd) {
        wb_surface_info si;
        if (!NT_SUCCESS(NtUserGetSurface(hwnd, &si))) { gdi_free(o); return NULL; }
        o->u.dc.surf = si.surface;
        o->u.dc.org_x = si.org_x;
        o->u.dc.org_y = si.org_y;
        o->u.dc.base_clip = (RECT){ si.clip.left, si.clip.top, si.clip.right, si.clip.bottom };
    }
    if (paint) { o->u.dc.paint = *paint; o->u.dc.has_paint = 1; }
    dc_defaults(o);
    return gdi_alloc(o);
}

int WbGdiReleaseDC(HDC hdc)
{
    gdiobj *o = gdi_get(hdc, OBJ_DC);
    if (!o || o->u.dc.memory) return 0;
    HWND hwnd = o->u.dc.hwnd;
    release_handle(o);
    if (hwnd) NtUserFlushSurface(hwnd);
    return 1;
}

GDI HDC CreateCompatibleDC(HDC hdc)
{
    (void)hdc;
    gdiobj *o = make(OBJ_MEMDC);
    if (!o) return NULL;
    o->u.dc.memory = 1;
    dc_defaults(o);
    default_bitmap->selected++;
    return gdi_alloc(o);
}

GDI HDC CreateDCW(LPCWSTR driver, LPCWSTR device, LPCWSTR port, const void *mode)
{
    (void)driver; (void)device; (void)port; (void)mode;
    return WbGdiGetDC(NULL, NULL);                    /* "DISPLAY": a DC with no pixels of its own */
}

GDI HDC CreateDCA(LPCSTR driver, LPCSTR device, LPCSTR port, const void *mode)
{
    (void)driver; (void)device; (void)port; (void)mode;
    return WbGdiGetDC(NULL, NULL);
}

GDI BOOL DeleteDC(HDC hdc)
{
    gdiobj *o = gdi_get(hdc, OBJ_DC);
    if (!o) return FALSE;
    if (o->u.dc.memory && o->u.dc.st.bitmap) o->u.dc.st.bitmap->selected--;
    HWND hwnd = o->u.dc.memory ? NULL : o->u.dc.hwnd;
    release_handle(o);
    if (hwnd) NtUserFlushSurface(hwnd);
    return TRUE;
}

GDI HGDIOBJ SelectObject(HDC hdc, HGDIOBJ h)
{
    gdiobj *dc = gdi_get(hdc, OBJ_DC), *o = gdi_get(h, 0);
    if (!dc || !o) return NULL;
    dcstate *s = &dc->u.dc.st;
    gdiobj *old = NULL;
    switch (o->type) {
    case OBJ_PEN:   old = s->pen; s->pen = o; break;
    case OBJ_BRUSH: old = s->brush; s->brush = o; break;
    case OBJ_FONT:  old = s->font; s->font = o; break;
    case OBJ_BITMAP:
        if (!dc->u.dc.memory) return NULL;
        if (o->selected && o != s->bitmap && !o->stock) return NULL;   /* in another DC */
        old = s->bitmap;
        if (old) old->selected--;
        s->bitmap = o;
        o->selected++;
        break;
    case OBJ_REGION: {
        s->has_clip = 1;
        s->clip = o->u.rgn.r;
        return (HGDIOBJ)(uintptr_t)2;                 /* SIMPLEREGION */
    }
    default: return NULL;
    }
    return old ? old->handle : NULL;
}

GDI HGDIOBJ GetCurrentObject(HDC hdc, UINT type)
{
    gdiobj *dc = gdi_get(hdc, OBJ_DC);
    if (!dc) return NULL;
    dcstate *s = &dc->u.dc.st;
    gdiobj *o = type == OBJ_PEN ? s->pen : type == OBJ_BRUSH ? s->brush : type == OBJ_FONT ? s->font :
                type == OBJ_BITMAP ? s->bitmap : NULL;
    return o ? o->handle : NULL;
}

GDI int SaveDC(HDC hdc)
{
    gdiobj *dc = gdi_get(hdc, OBJ_DC);
    if (!dc || dc->u.dc.nsaved == 16) return 0;
    dc->u.dc.saved[dc->u.dc.nsaved++] = dc->u.dc.st;
    if (dc->u.dc.st.bitmap) dc->u.dc.st.bitmap->selected++;
    return dc->u.dc.nsaved;
}

GDI BOOL RestoreDC(HDC hdc, int level)
{
    gdiobj *dc = gdi_get(hdc, OBJ_DC);
    if (!dc) return FALSE;
    int n = dc->u.dc.nsaved;
    int target = level < 0 ? n + level : level - 1;
    if (target < 0 || target >= n) return FALSE;
    for (int i = n - 1; i > target; i--) if (dc->u.dc.saved[i].bitmap) dc->u.dc.saved[i].bitmap->selected--;
    if (dc->u.dc.st.bitmap) dc->u.dc.st.bitmap->selected--;
    dc->u.dc.st = dc->u.dc.saved[target];
    dc->u.dc.nsaved = target;
    return TRUE;
}

#define DCSET(name, field, type)                                    \
    GDI type Set##name(HDC hdc, type v)                             \
    {                                                               \
        gdiobj *dc = gdi_get(hdc, OBJ_DC);                          \
        if (!dc) return (type)0;                                    \
        type old = (type)dc->u.dc.st.field;                         \
        dc->u.dc.st.field = v;                                      \
        return old;                                                 \
    }                                                               \
    GDI type Get##name(HDC hdc)                                     \
    {                                                               \
        gdiobj *dc = gdi_get(hdc, OBJ_DC);                          \
        return dc ? (type)dc->u.dc.st.field : (type)0;              \
    }

DCSET(TextColor, text_color, COLORREF)
DCSET(BkColor, bk_color, COLORREF)
DCSET(BkMode, bk_mode, int)
DCSET(ROP2, rop2, int)
DCSET(MapMode, map_mode, int)

GDI UINT SetTextAlign(HDC hdc, UINT align)
{
    gdiobj *dc = gdi_get(hdc, OBJ_DC);
    if (!dc) return 0xFFFFFFFF;                       /* GDI_ERROR */
    UINT old = (UINT)dc->u.dc.st.text_align;
    dc->u.dc.st.text_align = (int)align;
    return old;
}

GDI UINT GetTextAlign(HDC hdc)
{
    gdiobj *dc = gdi_get(hdc, OBJ_DC);
    return dc ? (UINT)dc->u.dc.st.text_align : 0xFFFFFFFF;
}

GDI COLORREF SetDCBrushColor(HDC hdc, COLORREF c) { (void)hdc; COLORREF o = stock[DC_BRUSH]->u.brush.color; stock[DC_BRUSH]->u.brush.color = c; return o; }
GDI COLORREF SetDCPenColor(HDC hdc, COLORREF c)   { (void)hdc; COLORREF o = stock[DC_PEN]->u.pen.color; stock[DC_PEN]->u.pen.color = c; return o; }

static BOOL org_set(HDC hdc, size_t off, int x, int y, POINT *old, int relative)
{
    gdiobj *dc = gdi_get(hdc, OBJ_DC);
    if (!dc) return FALSE;
    POINT *p = (POINT *)((char *)&dc->u.dc.st + off);
    if (old) *old = *p;
    if (relative) { p->x += x; p->y += y; } else { p->x = x; p->y = y; }
    return TRUE;
}

#define ST_OFF(f) __builtin_offsetof(dcstate, f)
GDI BOOL SetViewportOrgEx(HDC hdc, int x, int y, POINT *old)    { return org_set(hdc, ST_OFF(vp_org), x, y, old, 0); }
GDI BOOL OffsetViewportOrgEx(HDC hdc, int x, int y, POINT *old) { return org_set(hdc, ST_OFF(vp_org), x, y, old, 1); }
GDI BOOL SetWindowOrgEx(HDC hdc, int x, int y, POINT *old)      { return org_set(hdc, ST_OFF(win_org), x, y, old, 0); }
GDI BOOL OffsetWindowOrgEx(HDC hdc, int x, int y, POINT *old)   { return org_set(hdc, ST_OFF(win_org), x, y, old, 1); }

GDI BOOL GetViewportOrgEx(HDC hdc, POINT *p)
{
    gdiobj *dc = gdi_get(hdc, OBJ_DC);
    if (!dc || !p) return FALSE;
    *p = dc->u.dc.st.vp_org;
    return TRUE;
}

GDI BOOL GetWindowOrgEx(HDC hdc, POINT *p)
{
    gdiobj *dc = gdi_get(hdc, OBJ_DC);
    if (!dc || !p) return FALSE;
    *p = dc->u.dc.st.win_org;
    return TRUE;
}

GDI BOOL MoveToEx(HDC hdc, int x, int y, POINT *old)
{
    gdiobj *dc = gdi_get(hdc, OBJ_DC);
    if (!dc) return FALSE;
    if (old) *old = dc->u.dc.st.cur;
    dc->u.dc.st.cur = (POINT){ x, y };
    return TRUE;
}

GDI BOOL GetCurrentPositionEx(HDC hdc, POINT *p)
{
    gdiobj *dc = gdi_get(hdc, OBJ_DC);
    if (!dc || !p) return FALSE;
    *p = dc->u.dc.st.cur;
    return TRUE;
}

/* clipping: rectangles in logical (client) coordinates */
GDI int IntersectClipRect(HDC hdc, int l, int t, int r, int b)
{
    gdiobj *dc = gdi_get(hdc, OBJ_DC);
    if (!dc) return 0;
    dcstate *s = &dc->u.dc.st;
    RECT n = { l + s->vp_org.x - s->win_org.x, t + s->vp_org.y - s->win_org.y,
               r + s->vp_org.x - s->win_org.x, b + s->vp_org.y - s->win_org.y };
    if (s->has_clip) { RECT x; rect_and(&x, &s->clip, &n); s->clip = x; }
    else { s->clip = n; s->has_clip = 1; }
    return rect_empty(&s->clip) ? 1 : 2;
}

GDI int SelectClipRgn(HDC hdc, HRGN rgn)
{
    gdiobj *dc = gdi_get(hdc, OBJ_DC);
    if (!dc) return 0;
    if (!rgn) { dc->u.dc.st.has_clip = 0; return 1; }
    gdiobj *r = gdi_get(rgn, OBJ_REGION);
    if (!r) return 0;
    dc->u.dc.st.has_clip = 1;
    dc->u.dc.st.clip = r->u.rgn.r;
    return rect_empty(&r->u.rgn.r) ? 1 : 2;
}

GDI int GetClipBox(HDC hdc, RECT *r)
{
    gdiobj *dc = gdi_get(hdc, OBJ_DC);
    if (!dc || !r) return 0;
    pixview v;
    int ox, oy;
    RECT clip;
    if (!dc_view(dc, &v, &ox, &oy, &clip)) { *r = (RECT){ 0, 0, 0, 0 }; return 1; }
    dcstate *s = &dc->u.dc.st;
    /* back to logical coordinates */
    r->left = clip.left - ox - s->vp_org.x + s->win_org.x;
    r->right = clip.right - ox - s->vp_org.x + s->win_org.x;
    r->top = clip.top - oy - s->vp_org.y + s->win_org.y;
    r->bottom = clip.bottom - oy - s->vp_org.y + s->win_org.y;
    return rect_empty(r) ? 1 : 2;
}

GDI int GetDeviceCaps(HDC hdc, int index)
{
    (void)hdc;
    LONG sw = 1920, sh = 1080;
    NtUserGetSystemMetrics(0, &sw);
    NtUserGetSystemMetrics(1, &sh);
    switch (index) {
    case 0:   return 0x400;                 /* DRIVERVERSION */
    case 2:   return 1;                     /* TECHNOLOGY: DT_RASDISPLAY */
    case 4:   return sw * 254 / 960;        /* HORZSIZE (mm at 96 dpi) */
    case 6:   return sh * 254 / 960;        /* VERTSIZE */
    case 8:   return sw;                    /* HORZRES */
    case 10:  return sh;                    /* VERTRES */
    case 12:  return 32;                    /* BITSPIXEL */
    case 14:  return 1;                     /* PLANES */
    case 24:  return -1;                    /* NUMCOLORS */
    case 38:  return 0x7E99;                /* RASTERCAPS: BITBLT, BANDING, SCALING, BITMAP64, DI_BITMAP, DIBTODEV, BIGFONT, STRETCHBLT, STRETCHDIB */
    case 88:  return 96;                    /* LOGPIXELSX */
    case 90:  return 96;                    /* LOGPIXELSY */
    case 104: return 0;                     /* SIZEPALETTE */
    case 108: return 24;                    /* COLORRES */
    case 116: return 60;                    /* VREFRESH */
    case 117: return sh;                    /* DESKTOPVERTRES */
    case 118: return sw;                    /* DESKTOPHORZRES */
    default:  return 0;
    }
}

GDI BOOL GdiFlush(void) { return TRUE; }
