/* objects.c - GDI handle table, stock objects, pens, brushes, fonts,
 * regions, DCs and their state.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "gdi.h"
#include "wb/guiinfo.h"   /* WB_HWND_DESKTOP */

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

/* ---------------- regions: y-x banded rectangle lists ---------------- */

enum { NULLREGION = 1, SIMPLEREGION = 2, COMPLEXREGION = 3, RGN_AND = 1, RGN_OR = 2, RGN_XOR = 3, RGN_DIFF = 4, RGN_COPY = 5 };

static int rgn_kind(int n) { return n == 0 ? NULLREGION : n == 1 ? SIMPLEREGION : COMPLEXREGION; }

/* takes ownership of r */
static void rgn_take(gdiobj *o, RECT *r, int n)
{
    gdi_free(o->u.rgn.r);
    o->u.rgn.r = n > 0 ? r : NULL;
    o->u.rgn.n = n > 0 ? n : 0;
    if (n <= 0) gdi_free(r);
}

static int rgn_set_rect(gdiobj *o, int l, int t, int r, int b)
{
    RECT q = { l < r ? l : r, t < b ? t : b, l < r ? r : l, t < b ? b : t };
    if (rect_empty(&q)) { rgn_take(o, NULL, 0); return 1; }
    RECT *p = gdi_malloc(sizeof *p);
    if (!p) return 0;
    *p = q;
    rgn_take(o, p, 1);
    return 1;
}

static HRGN rgn_new(RECT *r, int n)
{
    gdiobj *o = make(OBJ_REGION);
    if (!o) { gdi_free(r); return NULL; }
    rgn_take(o, r, n);
    HANDLE h = gdi_alloc(o);
    if (!h) { gdi_free(o->u.rgn.r); gdi_free(o); }
    return h;
}

/* banded list from arbitrary rectangles */
static RECT *rects_normalize(const RECT *in, int nin, int *n)
{
    RECT *acc = NULL;
    int na = 0;
    for (int i = 0; i < nin; i++) {
        if (rect_empty(&in[i])) continue;
        int k;
        RECT *x = rects_op(acc, na, &in[i], 1, WBR_OR, &k);
        if (!x) { gdi_free(acc); *n = -1; return NULL; }
        gdi_free(acc);
        acc = x;
        na = k;
    }
    *n = na;
    return acc;
}

GDI HRGN CreateRectRgn(int l, int t, int r, int b)
{
    gdiobj *o = make(OBJ_REGION);
    if (!o) return NULL;
    if (!rgn_set_rect(o, l, t, r, b)) { gdi_free(o); return NULL; }
    HANDLE h = gdi_alloc(o);
    if (!h) { gdi_free(o->u.rgn.r); gdi_free(o); }
    return h;
}

GDI HRGN CreateRectRgnIndirect(const RECT *r) { return r ? CreateRectRgn(r->left, r->top, r->right, r->bottom) : NULL; }

/* ellipse inside (l,t)-(r,b) as one band per scanline, equal rows merged */
static HRGN ellipse_rgn(int l, int t, int r, int b, int ew, int eh)
{
    if (l > r) { int s = l; l = r; r = s; }
    if (t > b) { int s = t; t = b; b = s; }
    int w = r - l, h = b - t;
    if (ew > w) ew = w;
    if (eh > h) eh = h;
    if (w <= 0 || h <= 0) return rgn_new(NULL, 0);
    if (ew < 2 || eh < 2) return CreateRectRgn(l, t, r, b);
    RECT *out = gdi_malloc((size_t)h * sizeof *out);
    if (!out) return NULL;
    int n = 0;
    double a = ew / 2.0, bb = eh / 2.0;
    for (int y = 0; y < h; y++) {
        /* distance into a corner band; 0 in the straight middle */
        double dy = 0;
        if (y < eh / 2) dy = bb - (y + 0.5);
        else if (y >= h - eh / 2) dy = (y + 0.5) - (h - bb);
        int inset = 0;
        if (dy > 0) {
            double f = 1.0 - (dy * dy) / (bb * bb);
            double s = 0;
            if (f > 0) { __asm__("sqrtsd %1, %0" : "=x"(s) : "x"(f)); s *= a; }
            inset = (int)(a - s + 0.5);
        }
        RECT row = { l + inset, t + y, r - inset, t + y + 1 };
        if (rect_empty(&row)) continue;
        if (n && out[n - 1].left == row.left && out[n - 1].right == row.right && out[n - 1].bottom == row.top)
            out[n - 1].bottom = row.bottom;
        else out[n++] = row;
    }
    return rgn_new(out, n);
}

GDI HRGN CreateEllipticRgn(int l, int t, int r, int b) { return ellipse_rgn(l, t, r, b, r > l ? r - l : l - r, b > t ? b - t : t - b); }
GDI HRGN CreateEllipticRgnIndirect(const RECT *r) { return r ? CreateEllipticRgn(r->left, r->top, r->right, r->bottom) : NULL; }
GDI HRGN CreateRoundRectRgn(int l, int t, int r, int b, int ew, int eh) { return ellipse_rgn(l, t, r, b, ew, eh); }

GDI BOOL SetRectRgn(HRGN h, int l, int t, int r, int b)
{
    gdiobj *o = gdi_get(h, OBJ_REGION);
    return o && rgn_set_rect(o, l, t, r, b);
}

GDI int GetRgnBox(HRGN h, RECT *r)
{
    gdiobj *o = gdi_get(h, OBJ_REGION);
    if (!o || !r) return 0;
    wb_rect b = wbr_box(CWR(o->u.rgn.r), o->u.rgn.n);
    memcpy(r, &b, sizeof *r);
    return rgn_kind(o->u.rgn.n);
}

GDI int CombineRgn(HRGN dst, HRGN s1, HRGN s2, int mode)
{
    gdiobj *d = gdi_get(dst, OBJ_REGION), *a = gdi_get(s1, OBJ_REGION);
    if (!d || !a) return 0;
    if (mode == RGN_COPY) {
        if (d == a) return rgn_kind(d->u.rgn.n);
        RECT *c = NULL;
        if (a->u.rgn.n) {
            c = gdi_malloc((size_t)a->u.rgn.n * sizeof *c);
            if (!c) return 0;
            memcpy(c, a->u.rgn.r, (size_t)a->u.rgn.n * sizeof *c);
        }
        int n = a->u.rgn.n;
        rgn_take(d, c, n);
        return rgn_kind(n);
    }
    gdiobj *b = gdi_get(s2, OBJ_REGION);
    if (!b || mode < RGN_AND || mode > RGN_DIFF) return 0;
    int n;
    RECT *x = rects_op(a->u.rgn.r, a->u.rgn.n, b->u.rgn.r, b->u.rgn.n, mode, &n);
    if (!x) return 0;
    rgn_take(d, x, n);
    return rgn_kind(n);
}

GDI int OffsetRgn(HRGN h, int dx, int dy)
{
    gdiobj *o = gdi_get(h, OBJ_REGION);
    if (!o) return 0;
    for (int i = 0; i < o->u.rgn.n; i++) {
        o->u.rgn.r[i].left += dx; o->u.rgn.r[i].right += dx;
        o->u.rgn.r[i].top += dy; o->u.rgn.r[i].bottom += dy;
    }
    return rgn_kind(o->u.rgn.n);
}

GDI BOOL PtInRegion(HRGN h, int x, int y)
{
    gdiobj *o = gdi_get(h, OBJ_REGION);
    return o && wbr_contains(CWR(o->u.rgn.r), o->u.rgn.n, x, y);
}

GDI BOOL RectInRegion(HRGN h, const RECT *r)
{
    gdiobj *o = gdi_get(h, OBJ_REGION);
    if (!o || !r) return FALSE;
    RECT x;
    for (int i = 0; i < o->u.rgn.n; i++) if (rect_and(&x, &o->u.rgn.r[i], r)) return TRUE;
    return FALSE;
}

GDI BOOL EqualRgn(HRGN h1, HRGN h2)
{
    gdiobj *a = gdi_get(h1, OBJ_REGION), *b = gdi_get(h2, OBJ_REGION);
    if (!a || !b || a->u.rgn.n != b->u.rgn.n) return FALSE;
    for (int i = 0; i < a->u.rgn.n; i++) {
        const RECT *p = &a->u.rgn.r[i], *q = &b->u.rgn.r[i];
        if (p->left != q->left || p->top != q->top || p->right != q->right || p->bottom != q->bottom) return FALSE;
    }
    return TRUE;
}

/* RGNDATA: RGNDATAHEADER { dwSize = 32, iType = RDH_RECTANGLES, nCount, nRgnSize, rcBound } + rects */
GDI DWORD GetRegionData(HRGN h, DWORD size, void *out)
{
    gdiobj *o = gdi_get(h, OBJ_REGION);
    if (!o) return 0;
    DWORD need = 32 + (DWORD)o->u.rgn.n * sizeof(RECT);
    if (!out) return need;
    if (size < need) return 0;
    uint32_t *hd = out;
    hd[0] = 32; hd[1] = 1; hd[2] = (uint32_t)o->u.rgn.n; hd[3] = (DWORD)o->u.rgn.n * sizeof(RECT);
    wb_rect b = wbr_box(CWR(o->u.rgn.r), o->u.rgn.n);
    memcpy(hd + 4, &b, sizeof b);
    memcpy((uint8_t *)out + 32, o->u.rgn.r, (size_t)o->u.rgn.n * sizeof(RECT));
    return need;
}

GDI HRGN ExtCreateRegion(const void *xform, DWORD size, const void *data)
{
    (void)xform;                       /* transforms: not applied */
    if (!data || size < 32) return NULL;
    const uint32_t *hd = data;
    DWORD hsz = hd[0], cnt = hd[2];
    if (hsz < 32 || hsz + (uint64_t)cnt * sizeof(RECT) > size) return NULL;
    int n;
    RECT *r = rects_normalize((const RECT *)((const uint8_t *)data + hsz), (int)cnt, &n);
    if (n < 0) return NULL;
    return rgn_new(r, n);
}

GDI BOOL PatBlt(HDC hdc, int x, int y, int w, int h, DWORD rop);
GDI HGDIOBJ SelectObject(HDC hdc, HGDIOBJ h);

/* region painting: in logical coordinates, through the brush and PatBlt */
static BOOL rgn_paint(HDC hdc, HRGN h, HBRUSH br, DWORD rop)
{
    gdiobj *o = gdi_get(h, OBJ_REGION);
    if (!o) return FALSE;
    HGDIOBJ old = br ? SelectObject(hdc, br) : NULL;
    for (int i = 0; i < o->u.rgn.n; i++) {
        const RECT *r = &o->u.rgn.r[i];
        PatBlt(hdc, r->left, r->top, r->right - r->left, r->bottom - r->top, rop);
    }
    if (old) SelectObject(hdc, old);
    return TRUE;
}

GDI BOOL FillRgn(HDC hdc, HRGN h, HBRUSH br)  { return rgn_paint(hdc, h, br, 0x00F00021); }
GDI BOOL PaintRgn(HDC hdc, HRGN h)            { return rgn_paint(hdc, h, NULL, 0x00F00021); }
GDI BOOL InvertRgn(HDC hdc, HRGN h)           { return rgn_paint(hdc, h, NULL, 0x00550009); }

GDI BOOL FrameRgn(HDC hdc, HRGN h, HBRUSH br, int w, int hh)
{
    gdiobj *o = gdi_get(h, OBJ_REGION);
    if (!o) return FALSE;
    /* frame = region minus the region shrunk by (w, hh): approximated per rectangle */
    HGDIOBJ old = br ? SelectObject(hdc, br) : NULL;
    for (int i = 0; i < o->u.rgn.n; i++) {
        const RECT *r = &o->u.rgn.r[i];
        int rw = r->right - r->left, rh = r->bottom - r->top;
        PatBlt(hdc, r->left, r->top, rw, hh < rh ? hh : rh, 0x00F00021);
        PatBlt(hdc, r->left, r->bottom - hh, rw, hh < rh ? hh : rh, 0x00F00021);
        PatBlt(hdc, r->left, r->top, w < rw ? w : rw, rh, 0x00F00021);
        PatBlt(hdc, r->right - w, r->top, w < rw ? w : rw, rh, 0x00F00021);
    }
    if (old) SelectObject(hdc, old);
    return TRUE;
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
            if (o->u.bitmap.view) NtUnmapViewOfSection(NtCurrentProcess(), o->u.bitmap.view);
            else if (o->u.bitmap.dib) { PVOID b = o->u.bitmap.bits; SIZE_T s = 0; NtFreeVirtualMemory(NtCurrentProcess(), &b, &s, MEM_RELEASE); }
            else gdi_free(o->u.bitmap.bits);
        }
    }
    if (o->type == OBJ_REGION) gdi_free(o->u.rgn.r);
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
    s->graphics_mode = 1;                             /* GM_COMPATIBLE */
    s->poly_fill = 1;                                 /* ALTERNATE */
    s->xf_m11 = s->xf_m22 = 1.0f;
}

static RECT *rects_dup(const RECT *r, int n)
{
    if (n <= 0) return NULL;
    RECT *c = gdi_malloc((size_t)n * sizeof *c);
    if (c) memcpy(c, r, (size_t)n * sizeof *c);
    return c;
}

/* a saved/current state owns its clip list */
static void state_dup_clip(dcstate *s)
{
    if (!s->nclip) { s->clip = NULL; return; }
    s->clip = rects_dup(s->clip, s->nclip);
    if (!s->clip) s->nclip = 0;
}

/* everything a DC owns besides its handle */
static void dc_free_lists(gdiobj *o)
{
    gdi_free(o->u.dc.st.clip);
    for (int i = 0; i < o->u.dc.nsaved; i++) gdi_free(o->u.dc.saved[i].clip);
    gdi_free(o->u.dc.base);
    gdi_free(o->u.dc.path.pts);
    gdi_free(o->u.dc.cbuf);
    o->u.dc.cbuf = NULL;
}

/* a window DC's surface, origin and visible region, from the window manager now */
static int dc_load(gdiobj *o)
{
    const volatile uint32_t *gen = o->u.dc.surf ? o->u.dc.surf->layout : NULL;
    uint32_t seen = gen ? *gen : 0;              /* read first: a change during the call is seen next time */
    wb_surface_info si;
    if (!NT_SUCCESS(NtUserGetSurface(o->u.dc.hwnd, &si))) return 0;
    int n = si.nclip > WB_MAX_CLIP ? WB_MAX_CLIP : (int)si.nclip;
    RECT *base = n ? rects_dup((const RECT *)si.clips, n) : NULL;
    gdi_free(o->u.dc.base);
    o->u.dc.surf = si.surface;
    o->u.dc.org_x = si.org_x;
    o->u.dc.org_y = si.org_y;
    o->u.dc.base = base;
    o->u.dc.nbase = base ? n : 0;
    if (!gen && si.surface && si.surface->layout) seen = *si.surface->layout;
    o->u.dc.layout = seen;
    return 1;
}

/* window DCs live on (CS_OWNDC, GL programs keep one for good): catch up
 * with moves, resizes and visibility changes since the DC last looked */
void dc_refresh(gdiobj *o)
{
    if (o->u.dc.memory || !o->u.dc.hwnd || o->u.dc.has_paint) return;
    wb_surface *s = o->u.dc.surf;
    if (s && s->layout && *s->layout == o->u.dc.layout) return;
    dc_load(o);
}

HDC WbGdiGetDC(HWND hwnd, const RECT *paint)
{
    gdiobj *o = make(OBJ_DC);
    if (!o) return NULL;
    o->u.dc.hwnd = hwnd;
    if (hwnd && !dc_load(o)) { gdi_free(o); return NULL; }
    if (paint) { o->u.dc.paint = *paint; o->u.dc.has_paint = 1; }
    dc_defaults(o);
    return gdi_alloc(o);
}

/* WindowFromDC: the screen DC (GetDC(NULL)) belongs to the desktop window;
 * ANGLE takes a native display for valid only when this is not NULL */
HWND WbGdiDCWindow(HDC hdc)
{
    gdiobj *o = gdi_get(hdc, OBJ_DC);
    if (!o || o->u.dc.memory) return NULL;
    return o->u.dc.hwnd ? o->u.dc.hwnd : (HWND)(uintptr_t)WB_HWND_DESKTOP;
}

int WbGdiReleaseDC(HDC hdc)
{
    gdiobj *o = gdi_get(hdc, OBJ_DC);
    if (!o || o->u.dc.memory) return 0;
    HWND hwnd = o->u.dc.hwnd;
    dc_free_lists(o);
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
    dc_free_lists(o);
    release_handle(o);
    if (hwnd) NtUserFlushSurface(hwnd);
    return TRUE;
}

GDI int ExtSelectClipRgn(HDC hdc, HRGN rgn, int mode);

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
    case OBJ_REGION:
        return (HGDIOBJ)(uintptr_t)(unsigned)ExtSelectClipRgn(hdc, h, 5 /* RGN_COPY */);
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
    dc->u.dc.saved[dc->u.dc.nsaved] = dc->u.dc.st;
    state_dup_clip(&dc->u.dc.saved[dc->u.dc.nsaved]);
    dc->u.dc.nsaved++;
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
    for (int i = n - 1; i > target; i--) {
        if (dc->u.dc.saved[i].bitmap) dc->u.dc.saved[i].bitmap->selected--;
        gdi_free(dc->u.dc.saved[i].clip);
    }
    if (dc->u.dc.st.bitmap) dc->u.dc.st.bitmap->selected--;
    gdi_free(dc->u.dc.st.clip);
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
    path_moveto(hdc, x, y);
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

/* clipping: the user clip is a banded list in device (client) coordinates;
 * rectangles given to IntersectClipRect/ExcludeClipRect are logical */

static void clip_take(dcstate *s, RECT *r, int n)
{
    gdi_free(s->clip);
    s->clip = n > 0 ? r : NULL;
    s->nclip = n > 0 ? n : 0;
    if (n <= 0) gdi_free(r);
    s->has_clip = 1;
}

static RECT logical_rect(const dcstate *s, int l, int t, int r, int b)
{
    int dx = s->vp_org.x - s->win_org.x + (int)s->xf_dx, dy = s->vp_org.y - s->win_org.y + (int)s->xf_dy;
    RECT q = { (l < r ? l : r) + dx, (t < b ? t : b) + dy, (l < r ? r : l) + dx, (t < b ? b : t) + dy };
    return q;
}

static int clip_result(gdiobj *dc)
{
    pixview v;
    int ox, oy;
    clipset c;
    if (!dc_view(dc, &v, &ox, &oy, &c)) return NULLREGION;
    return c.n == 1 ? SIMPLEREGION : COMPLEXREGION;
}

/* combine the user clip with a list; without a user clip the "current"
 * clip is everything, so AND/COPY take the list, DIFF/XOR start from the surface */
static int clip_combine(gdiobj *dc, const RECT *r, int n, int mode)
{
    dcstate *s = &dc->u.dc.st;
    if (mode == RGN_COPY || (!s->has_clip && (mode == RGN_AND || mode == RGN_OR))) {
        if (mode == RGN_OR && !s->has_clip) return clip_result(dc);   /* everything OR x = everything */
        RECT *c = NULL;
        if (n) { c = gdi_malloc((size_t)n * sizeof *c); if (!c) return 0; memcpy(c, r, (size_t)n * sizeof *c); }
        clip_take(s, c, n);
        return clip_result(dc);
    }
    RECT big = { -0x4000000, -0x4000000, 0x4000000, 0x4000000 };
    const RECT *cur = s->has_clip ? s->clip : &big;
    int ncur = s->has_clip ? s->nclip : 1;
    int k;
    RECT *x = rects_op(cur, ncur, r, n, mode, &k);
    if (!x) return 0;
    clip_take(s, x, k);
    return clip_result(dc);
}

int dc_clip_combine(gdiobj *dc, const RECT *r, int n, int mode) { return clip_combine(dc, r, n, mode); }
HRGN rgn_from_rects(RECT *r, int n) { return rgn_new(r, n); }

GDI int IntersectClipRect(HDC hdc, int l, int t, int r, int b)
{
    gdiobj *dc = gdi_get(hdc, OBJ_DC);
    if (!dc) return 0;
    RECT q = logical_rect(&dc->u.dc.st, l, t, r, b);
    return clip_combine(dc, &q, rect_empty(&q) ? 0 : 1, RGN_AND);
}

GDI int ExcludeClipRect(HDC hdc, int l, int t, int r, int b)
{
    gdiobj *dc = gdi_get(hdc, OBJ_DC);
    if (!dc) return 0;
    RECT q = logical_rect(&dc->u.dc.st, l, t, r, b);
    if (rect_empty(&q)) return clip_result(dc);
    return clip_combine(dc, &q, 1, RGN_DIFF);
}

GDI int ExtSelectClipRgn(HDC hdc, HRGN rgn, int mode)
{
    gdiobj *dc = gdi_get(hdc, OBJ_DC);
    if (!dc) return 0;
    if (!rgn) {
        if (mode != RGN_COPY) return 0;
        gdi_free(dc->u.dc.st.clip);
        dc->u.dc.st.clip = NULL;
        dc->u.dc.st.nclip = 0;
        dc->u.dc.st.has_clip = 0;
        return clip_result(dc);
    }
    gdiobj *r = gdi_get(rgn, OBJ_REGION);
    if (!r || mode < RGN_AND || mode > RGN_COPY) return 0;
    return clip_combine(dc, r->u.rgn.r, r->u.rgn.n, mode);
}

GDI int SelectClipRgn(HDC hdc, HRGN rgn) { return ExtSelectClipRgn(hdc, rgn, RGN_COPY); }

GDI int OffsetClipRgn(HDC hdc, int dx, int dy)
{
    gdiobj *dc = gdi_get(hdc, OBJ_DC);
    if (!dc) return 0;
    dcstate *s = &dc->u.dc.st;
    for (int i = 0; i < s->nclip; i++) {
        s->clip[i].left += dx; s->clip[i].right += dx;
        s->clip[i].top += dy; s->clip[i].bottom += dy;
    }
    return clip_result(dc);
}

/* 1: copied into rgn; 0: no user clip; -1: error */
GDI int GetClipRgn(HDC hdc, HRGN rgn)
{
    gdiobj *dc = gdi_get(hdc, OBJ_DC), *r = gdi_get(rgn, OBJ_REGION);
    if (!dc || !r) return -1;
    dcstate *s = &dc->u.dc.st;
    if (!s->has_clip) return 0;
    RECT *c = NULL;
    if (s->nclip) { c = gdi_malloc((size_t)s->nclip * sizeof *c); if (!c) return -1; memcpy(c, s->clip, (size_t)s->nclip * sizeof *c); }
    rgn_take(r, c, s->nclip);
    return 1;
}

/* SYSRGN (4): the visible region, screen coordinates are not tracked: client */
GDI int GetRandomRgn(HDC hdc, HRGN rgn, int which)
{
    gdiobj *dc = gdi_get(hdc, OBJ_DC), *r = gdi_get(rgn, OBJ_REGION);
    if (!dc || !r) return -1;
    if (which == 1) return GetClipRgn(hdc, rgn);
    pixview v;
    int ox, oy;
    clipset c;
    if (!dc_view(dc, &v, &ox, &oy, &c)) { rgn_take(r, NULL, 0); return 1; }
    RECT *p = gdi_malloc((size_t)(c.n ? c.n : 1) * sizeof *p);
    if (!p) return -1;
    for (int i = 0; i < c.n; i++) p[i] = (RECT){ c.r[i].left - ox, c.r[i].top - oy, c.r[i].right - ox, c.r[i].bottom - oy };
    rgn_take(r, p, c.n);
    return 1;
}

GDI BOOL PtVisible(HDC hdc, int x, int y)
{
    gdiobj *dc = gdi_get(hdc, OBJ_DC);
    if (!dc) return FALSE;
    pixview v;
    int ox, oy;
    clipset c;
    if (!dc_view(dc, &v, &ox, &oy, &c)) return FALSE;
    dcstate *s = &dc->u.dc.st;
    return clip_has(&c, x + ox + s->vp_org.x - s->win_org.x, y + oy + s->vp_org.y - s->win_org.y);
}

GDI BOOL RectVisible(HDC hdc, const RECT *r)
{
    gdiobj *dc = gdi_get(hdc, OBJ_DC);
    if (!dc || !r) return FALSE;
    pixview v;
    int ox, oy;
    clipset c;
    if (!dc_view(dc, &v, &ox, &oy, &c)) return FALSE;
    RECT q = logical_rect(&dc->u.dc.st, r->left, r->top, r->right, r->bottom);
    q.left += ox; q.right += ox; q.top += oy; q.bottom += oy;
    RECT x;
    for (int i = 0; i < c.n; i++) if (rect_and(&x, &c.r[i], &q)) return TRUE;
    return FALSE;
}

GDI int GetClipBox(HDC hdc, RECT *r)
{
    gdiobj *dc = gdi_get(hdc, OBJ_DC);
    if (!dc || !r) return 0;
    pixview v;
    int ox, oy;
    clipset c;
    if (!dc_view(dc, &v, &ox, &oy, &c)) { *r = (RECT){ 0, 0, 0, 0 }; return NULLREGION; }
    dcstate *s = &dc->u.dc.st;
    /* back to logical coordinates */
    r->left = c.box.left - ox - s->vp_org.x + s->win_org.x;
    r->right = c.box.right - ox - s->vp_org.x + s->win_org.x;
    r->top = c.box.top - oy - s->vp_org.y + s->win_org.y;
    r->bottom = c.box.bottom - oy - s->vp_org.y + s->win_org.y;
    return c.n == 1 ? SIMPLEREGION : COMPLEXREGION;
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
    case 88:                                /* LOGPIXELSX */
    case 90: {                              /* LOGPIXELSY: the system DPI */
        wb_dpi_info i;
        return NT_SUCCESS(NtUserWbDpi(WB_DPI_GET_PROCESS, 0, &i)) ? (int)i.system_dpi : 96;
    }
    case 104: return 0;                     /* SIZEPALETTE */
    case 108: return 24;                    /* COLORRES */
    case 116: return 60;                    /* VREFRESH */
    case 117: return sh;                    /* DESKTOPVERTRES */
    case 118: return sw;                    /* DESKTOPHORZRES */
    default:  return 0;
    }
}

GDI BOOL GdiFlush(void) { return TRUE; }
