/* draw.c - pixels: lines, rectangles, ellipses, polygons, blits, bitmaps
 * and DIBs. Everything is 32-bit BGRX; raster operations use the generic
 * ternary ROP formula, so every one of the 256 ROP3 codes works.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "gdi.h"

uint32_t colorref_to_px(COLORREF c) { return ((c & 0xFF) << 16) | (c & 0xFF00) | ((c >> 16) & 0xFF); }
COLORREF px_to_colorref(uint32_t p) { return ((p >> 16) & 0xFF) | (p & 0xFF00) | ((p & 0xFF) << 16); }

/* every rectangle of cs intersected with r (keeps the banding) */
void clip_and_rect(clipset *cs, const RECT *r)
{
    int k = 0;
    for (int i = 0; i < cs->n; i++) if (rect_and(&cs->r[k], &cs->r[i], r)) k++;
    cs->n = k;
    cs->box = (RECT){ 0, 0, 0, 0 };
    wb_rect b = wbr_box(CWR(cs->r), k);
    memcpy(&cs->box, &b, sizeof b);
}

int clip_has(const clipset *cs, int x, int y)
{
    if (x < cs->box.left || x >= cs->box.right || y < cs->box.top || y >= cs->box.bottom) return 0;
    return wbr_contains(CWR(cs->r), cs->n, x, y);
}

/* a op b as a fresh heap list */
RECT *rects_op(const RECT *a, int na, const RECT *b, int nb, int op, int *n)
{
    int cap = 2 * (na + nb) + 8;
    int32_t *scratch = gdi_malloc(WBR_SCRATCH(na, nb) * sizeof(int32_t));
    for (;;) {
        RECT *out = gdi_malloc((size_t)cap * sizeof *out);
        if (!out || !scratch) { gdi_free(out); gdi_free(scratch); *n = -1; return NULL; }
        int r = wbr_op(CWR(a), na, CWR(b), nb, op, WR(out), cap, scratch);
        if (r >= 0) { gdi_free(scratch); *n = r; return out; }
        gdi_free(out);
        cap *= 4;
    }
}

/* where a DC draws: pixels, device origin of logical (0,0) before the
 * viewport/window origins, effective clip in device coordinates */
int dc_view(gdiobj *dc, pixview *v, int *ox, int *oy, clipset *cs)
{
    cs->n = 0;
    cs->r = cs->local;
    cs->box = (RECT){ 0, 0, 0, 0 };
    if (dc->u.dc.memory) {
        gdiobj *b = dc->u.dc.st.bitmap;
        if (!b || b->u.bitmap.bpp != 32 || !b->u.bitmap.bits) return 0;
        v->bits = bmp_row(b, 0);
        v->w = b->u.bitmap.w;
        v->h = b->u.bitmap.h;
        v->stride = bmp_stride(b);
        *ox = *oy = 0;
        cs->r[0] = (RECT){ 0, 0, v->w, v->h };
        cs->n = 1;
    } else {
        dc_refresh(dc);
        wb_surface *s = dc->u.dc.surf;
        if (!s || !s->bits) return 0;
        v->bits = s->bits;
        v->w = s->width;
        v->h = s->height;
        v->stride = s->stride;
        *ox = dc->u.dc.org_x;
        *oy = dc->u.dc.org_y;
        int n = dc->u.dc.nbase < MAX_CLIP ? dc->u.dc.nbase : MAX_CLIP;
        memcpy(cs->r, dc->u.dc.base, (size_t)n * sizeof(RECT));
        cs->n = n;
    }
    RECT full = { 0, 0, v->w, v->h };
    clip_and_rect(cs, &full);
    if (!dc->u.dc.memory && dc->u.dc.has_paint) {
        RECT p = { dc->u.dc.paint.left + *ox, dc->u.dc.paint.top + *oy, dc->u.dc.paint.right + *ox, dc->u.dc.paint.bottom + *oy };
        clip_and_rect(cs, &p);
    }
    dcstate *st = &dc->u.dc.st;
    if (st->has_clip && cs->n) {
        if (st->nclip == 1) {
            RECT u = { st->clip[0].left + *ox, st->clip[0].top + *oy, st->clip[0].right + *ox, st->clip[0].bottom + *oy };
            clip_and_rect(cs, &u);
        } else if (!st->nclip) {
            cs->n = 0;
            cs->box = (RECT){ 0, 0, 0, 0 };
        } else {
            RECT *u = gdi_malloc((size_t)st->nclip * sizeof *u);
            if (u) {
                for (int i = 0; i < st->nclip; i++)
                    u[i] = (RECT){ st->clip[i].left + *ox, st->clip[i].top + *oy, st->clip[i].right + *ox, st->clip[i].bottom + *oy };
                int n;
                RECT *x = rects_op(cs->r, cs->n, u, st->nclip, WBR_AND, &n);
                if (x && n <= MAX_CLIP) { memcpy(cs->r, x, (size_t)n * sizeof *x); cs->n = n; gdi_free(x); }
                else if (x) {                       /* longer than the local list: kept by the DC */
                    if (dc->u.dc.ccap < n) {          /* (the same DC viewed twice gets the same list) */
                        gdi_free(dc->u.dc.cbuf);
                        dc->u.dc.cbuf = x;
                        dc->u.dc.ccap = n;
                    } else {
                        memcpy(dc->u.dc.cbuf, x, (size_t)n * sizeof *x);
                        gdi_free(x);
                    }
                    cs->r = dc->u.dc.cbuf;
                    cs->n = n;
                }
                gdi_free(u);
                clip_and_rect(cs, &full);           /* recompute the box */
            }
        }
    }
    return cs->n > 0;
}

void dc_dirty(gdiobj *dc, const RECT *r)
{
    if (dc->u.dc.memory || !dc->u.dc.surf || rect_empty(r)) return;
    wb_rect *d = &dc->u.dc.surf->dirty;
    if (d->left >= d->right || d->top >= d->bottom) { *d = (wb_rect){ r->left, r->top, r->right, r->bottom }; return; }
    if (r->left < d->left) d->left = r->left;
    if (r->top < d->top) d->top = r->top;
    if (r->right > d->right) d->right = r->right;
    if (r->bottom > d->bottom) d->bottom = r->bottom;
}

/* logical -> device */
typedef struct { gdiobj *dc; pixview v; int dx, dy; clipset cs; RECT drawn; } ctx;

static int ctx_init(ctx *c, HDC hdc)
{
    c->dc = gdi_get(hdc, OBJ_DC);
    if (!c->dc) return -1;
    int ox, oy;
    if (!dc_view(c->dc, &c->v, &ox, &oy, &c->cs)) return 0;
    dcstate *s = &c->dc->u.dc.st;
    c->dx = ox + s->vp_org.x - s->win_org.x + (int)s->xf_dx;
    c->dy = oy + s->vp_org.y - s->win_org.y + (int)s->xf_dy;
    c->drawn = (RECT){ 0, 0, 0, 0 };
    return 1;
}

static void ctx_done(ctx *c) { dc_dirty(c->dc, &c->drawn); }

static void grow(RECT *d, int l, int t, int r, int b)
{
    if (rect_empty(d)) { *d = (RECT){ l, t, r, b }; return; }
    if (l < d->left) d->left = l;
    if (t < d->top) d->top = t;
    if (r > d->right) d->right = r;
    if (b > d->bottom) d->bottom = b;
}

static inline uint32_t rop3(uint32_t code, uint32_t p, uint32_t s, uint32_t d)
{
    switch (code) {                 /* the common ones, fast */
    case 0xCC: return s;
    case 0xF0: return p;
    case 0x00: return 0;
    case 0xFF: return 0xFFFFFF;
    case 0x55: return ~d;
    case 0x66: return s ^ d;
    case 0x88: return s & d;
    case 0xEE: return s | d;
    case 0x5A: return p ^ d;
    case 0x33: return ~s;
    }
    uint32_t r = 0;
    for (int i = 0; i < 8; i++)
        if (code & (1u << i)) r |= ((i & 4) ? p : ~p) & ((i & 2) ? s : ~s) & ((i & 1) ? d : ~d);
    return r;
}

/* fill a device rectangle with a color under a ROP3 (pattern = color) */
static void fill_dev(ctx *c, int l, int t, int r, int b, uint32_t px, uint32_t code)
{
    RECT q = { l, t, r, b }, x;
    if (!rect_and(&x, &q, &c->cs.box)) return;
    for (int k = 0; k < c->cs.n; k++) {
        RECT y0;
        if (!rect_and(&y0, &x, &c->cs.r[k])) continue;
        for (int y = y0.top; y < y0.bottom; y++) {
            uint32_t *row = c->v.bits + (ptrdiff_t)y * c->v.stride;
            if (code == 0xF0) { for (int i = y0.left; i < y0.right; i++) row[i] = px; }
            else for (int i = y0.left; i < y0.right; i++) row[i] = (rop3(code, px, 0, row[i]) & 0xFFFFFF);
        }
        grow(&c->drawn, y0.left, y0.top, y0.right, y0.bottom);
    }
}

static void plot(ctx *c, int x, int y, uint32_t px)
{
    if (!clip_has(&c->cs, x, y)) return;
    c->v.bits[(ptrdiff_t)y * c->v.stride + x] = px;
    grow(&c->drawn, x, y, x + 1, y + 1);
}

static int pen_on(gdiobj *pen) { return pen && pen->u.pen.style != 5; }
static int brush_on(gdiobj *br) { return br && br->u.brush.style != 1; }

static void thick_plot(ctx *c, int x, int y, int w, uint32_t px)
{
    if (w <= 1) { plot(c, x, y, px); return; }
    fill_dev(c, x - w / 2, y - w / 2, x - w / 2 + w, y - w / 2 + w, px, 0xF0);
}

/* Bresenham, end point excluded (like LineTo) */
static void line_dev(ctx *c, int x0, int y0, int x1, int y1, gdiobj *pen)
{
    uint32_t px = colorref_to_px(pen->u.pen.color);
    int w = pen->u.pen.width, dash = pen->u.pen.style >= 1 && pen->u.pen.style <= 4, step = 0;
    int dx = x1 > x0 ? x1 - x0 : x0 - x1, dy = y1 > y0 ? y0 - y1 : y1 - y0;
    int sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1, err = dx + dy;
    while (x0 != x1 || y0 != y1) {
        if (!dash || (step++ / 4) % 2 == 0) thick_plot(c, x0, y0, w, px);
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

GDI BOOL LineTo(HDC hdc, int x, int y)
{
    if (path_lineto(hdc, x, y)) { gdiobj *dc = gdi_get(hdc, OBJ_DC); dc->u.dc.st.cur = (POINT){ x, y }; return TRUE; }
    ctx c;
    int r = ctx_init(&c, hdc);
    if (r < 0) return FALSE;
    dcstate *s = &c.dc->u.dc.st;
    if (r && pen_on(s->pen)) { line_dev(&c, s->cur.x + c.dx, s->cur.y + c.dy, x + c.dx, y + c.dy, s->pen); ctx_done(&c); }
    s->cur = (POINT){ x, y };
    return TRUE;
}

GDI BOOL Polyline(HDC hdc, const POINT *pts, int n)
{
    if (!pts || n < 2) return FALSE;
    gdiobj *pdc = gdi_get(hdc, OBJ_DC);
    if (pdc && pdc->u.dc.path.state == 1) {
        POINT save = pdc->u.dc.st.cur;
        path_moveto(hdc, pts[0].x, pts[0].y);
        for (int i = 1; i < n; i++) path_lineto(hdc, pts[i].x, pts[i].y);
        pdc->u.dc.st.cur = save;
        return TRUE;
    }
    ctx c;
    int r = ctx_init(&c, hdc);
    if (r < 0) return FALSE;
    dcstate *s = &c.dc->u.dc.st;
    if (r && pen_on(s->pen)) {
        for (int i = 1; i < n; i++) line_dev(&c, pts[i - 1].x + c.dx, pts[i - 1].y + c.dy, pts[i].x + c.dx, pts[i].y + c.dy, s->pen);
        ctx_done(&c);
    }
    return TRUE;
}

GDI BOOL PolylineTo(HDC hdc, const POINT *pts, DWORD n)
{
    for (DWORD i = 0; i < n; i++) if (!LineTo(hdc, pts[i].x, pts[i].y)) return FALSE;
    return TRUE;
}

GDI BOOL Rectangle(HDC hdc, int l, int t, int r, int b)
{
    POINT q[4] = { { l, t }, { r, t }, { r, b }, { l, b } };
    if (path_polygon(hdc, q, 4)) return TRUE;
    ctx c;
    int ok = ctx_init(&c, hdc);
    if (ok < 0) return FALSE;
    if (!ok) return TRUE;
    dcstate *s = &c.dc->u.dc.st;
    if (l > r) { int k = l; l = r; r = k; }
    if (t > b) { int k = t; t = b; b = k; }
    l += c.dx; r += c.dx; t += c.dy; b += c.dy;
    int pw = pen_on(s->pen) ? s->pen->u.pen.width : 0;
    if (brush_on(s->brush)) {
        uint32_t px = colorref_to_px(s->brush->u.brush.color);
        if (pw) fill_dev(&c, l + pw, t + pw, r - pw, b - pw, px, 0xF0);
        else fill_dev(&c, l, t, r - 1, b - 1, px, 0xF0);          /* no pen: one pixel smaller */
    }
    if (pw) {
        uint32_t px = colorref_to_px(s->pen->u.pen.color);
        fill_dev(&c, l, t, r, t + pw, px, 0xF0);
        fill_dev(&c, l, b - pw, r, b, px, 0xF0);
        fill_dev(&c, l, t, l + pw, b, px, 0xF0);
        fill_dev(&c, r - pw, t, r, b, px, 0xF0);
    }
    ctx_done(&c);
    return TRUE;
}

static double sqrt_(double x)
{
    if (x <= 0) return 0;
    double g = x > 1 ? x : 1;
    for (int i = 0; i < 30; i++) g = 0.5 * (g + x / g);
    return g;
}

/* horizontal span of an ellipse inscribed in [l,r) x [t,b) at row y */
static int ellipse_span(int l, int t, int r, int b, int y, int *x0, int *x1)
{
    double cx = (l + r) / 2.0, cy = (t + b) / 2.0, rx = (r - l) / 2.0, ry = (b - t) / 2.0;
    if (rx <= 0 || ry <= 0) return 0;
    double dy = (y + 0.5 - cy) / ry;
    if (dy < -1 || dy > 1) return 0;
    double half = rx * sqrt_(1 - dy * dy);
    *x0 = (int)(cx - half + 0.5);
    *x1 = (int)(cx + half + 0.5);
    return *x1 > *x0;
}

/* span at row y of a rectangle with elliptic corners ew x eh
 * (ew = width, eh = height: an ellipse) */
static int shape_span(int l, int t, int r, int b, int ew, int eh, int y, int *x0, int *x1)
{
    if (y < t || y >= b || r <= l) return 0;
    if (ew > r - l) ew = r - l;
    if (eh > b - t) eh = b - t;
    if (ew < 2 || eh < 2) { *x0 = l; *x1 = r; return 1; }
    int hy = eh / 2, e0, e1;
    if (y < t + hy) {
        if (!ellipse_span(l, t, l + ew, t + eh, y, &e0, &e1)) return 0;
    } else if (y >= b - eh + hy) {
        if (!ellipse_span(l, b - eh, l + ew, b, y, &e0, &e1)) return 0;
    } else { *x0 = l; *x1 = r; return 1; }
    *x0 = e0;
    *x1 = r - (e0 - l);
    return *x1 > *x0;
}

/* rounded shape outline as a polygon (logical coordinates, for paths) */
static int shape_path(HDC hdc, int l, int t, int r, int b, int ew, int eh)
{
    gdiobj *dc = gdi_get(hdc, OBJ_DC);
    if (!dc || dc->u.dc.path.state != 1 || b <= t) return 0;
    int n = 2 * (b - t);
    POINT *p = gdi_malloc((size_t)n * sizeof *p);
    if (!p) return 1;
    int k = 0;
    for (int y = t; y < b; y++) { int a, z; if (shape_span(l, t, r, b, ew, eh, y, &a, &z)) p[k++] = (POINT){ a, y }; }
    for (int y = b - 1; y >= t; y--) { int a, z; if (shape_span(l, t, r, b, ew, eh, y, &a, &z)) p[k++] = (POINT){ z, y + 1 }; }
    if (k >= 3) path_polygon(hdc, p, k);
    gdi_free(p);
    return 1;
}

static BOOL shape(HDC hdc, int l, int t, int r, int b, int ew, int eh)
{
    if (l > r) { int k = l; l = r; r = k; }
    if (t > b) { int k = t; t = b; b = k; }
    if (shape_path(hdc, l, t, r, b, ew, eh)) return TRUE;
    ctx c;
    int ok = ctx_init(&c, hdc);
    if (ok < 0) return FALSE;
    if (!ok) return TRUE;
    dcstate *s = &c.dc->u.dc.st;
    l += c.dx; r += c.dx; t += c.dy; b += c.dy;
    int pw = pen_on(s->pen) ? s->pen->u.pen.width : 0;
    for (int y = t; y < b; y++) {
        int x0, x1;
        if (!shape_span(l, t, r, b, ew, eh, y, &x0, &x1)) continue;
        int i0 = x1, i1 = x1;                  /* inner span: inside the pen ring */
        int inner = shape_span(l + pw, t + pw, r - pw, b - pw, ew - 2 * pw, eh - 2 * pw, y, &i0, &i1);
        if (!inner) { i0 = x1; i1 = x1; }
        if (pw) {
            uint32_t pc = colorref_to_px(s->pen->u.pen.color);
            fill_dev(&c, x0, y, inner ? i0 : x1, y + 1, pc, 0xF0);
            if (inner) fill_dev(&c, i1, y, x1, y + 1, pc, 0xF0);
        }
        if (brush_on(s->brush) && inner)
            fill_dev(&c, i0, y, i1, y + 1, colorref_to_px(s->brush->u.brush.color), 0xF0);
    }
    ctx_done(&c);
    return TRUE;
}

GDI BOOL RoundRect(HDC hdc, int l, int t, int r, int b, int w, int h)
{
    return shape(hdc, l, t, r, b, w < 0 ? -w : w, h < 0 ? -h : h);
}

GDI BOOL Ellipse(HDC hdc, int l, int t, int r, int b)
{
    int w = r > l ? r - l : l - r, h = b > t ? b - t : t - b;
    return shape(hdc, l, t, r, b, w, h);
}

/* filled with the DC's fill mode (path.c scan converter), then the outline */
GDI BOOL Polygon(HDC hdc, const POINT *pts, int n)
{
    if (!pts || n < 2) return FALSE;
    if (path_polygon(hdc, pts, n)) return TRUE;
    gdiobj *dc = gdi_get(hdc, OBJ_DC);
    if (!dc) return FALSE;
    if (n >= 3) dc_fill_polygon(hdc, pts, &n, 1, dc->u.dc.st.poly_fill, 0, 1);
    ctx c;
    int ok = ctx_init(&c, hdc);
    if (ok <= 0) return ok == 0;
    dcstate *s = &c.dc->u.dc.st;
    if (pen_on(s->pen)) {
        for (int i = 0; i < n; i++)
            line_dev(&c, pts[i].x + c.dx, pts[i].y + c.dy, pts[(i + 1) % n].x + c.dx, pts[(i + 1) % n].y + c.dy, s->pen);
        ctx_done(&c);
    }
    return TRUE;
}

GDI COLORREF SetPixel(HDC hdc, int x, int y, COLORREF color)
{
    ctx c;
    if (ctx_init(&c, hdc) <= 0) return CLR_INVALID;
    x += c.dx; y += c.dy;
    if (!clip_has(&c.cs, x, y)) return CLR_INVALID;
    plot(&c, x, y, colorref_to_px(color));
    ctx_done(&c);
    return color & 0xFFFFFF;
}

GDI BOOL SetPixelV(HDC hdc, int x, int y, COLORREF color) { return SetPixel(hdc, x, y, color) != CLR_INVALID; }

GDI COLORREF GetPixel(HDC hdc, int x, int y)
{
    ctx c;
    if (ctx_init(&c, hdc) <= 0) return CLR_INVALID;
    x += c.dx; y += c.dy;
    if (!clip_has(&c.cs, x, y)) return CLR_INVALID;
    return px_to_colorref(c.v.bits[(ptrdiff_t)y * c.v.stride + x]);
}

GDI BOOL PatBlt(HDC hdc, int x, int y, int w, int h, DWORD rop)
{
    ctx c;
    int ok = ctx_init(&c, hdc);
    if (ok < 0) return FALSE;
    if (!ok) return TRUE;
    gdiobj *br = c.dc->u.dc.st.brush;
    uint32_t px = brush_on(br) ? colorref_to_px(br->u.brush.color) : 0;
    if (w < 0) { x += w; w = -w; }
    if (h < 0) { y += h; h = -h; }
    fill_dev(&c, x + c.dx, y + c.dy, x + c.dx + w, y + c.dy + h, px, (rop >> 16) & 0xFF);
    ctx_done(&c);
    return TRUE;
}

/* ---------------- blits ---------------- */

static int uses_src(uint32_t code) { return ((code >> 2) & 0x33) != (code & 0x33); }

GDI BOOL StretchBlt(HDC hdst, int x, int y, int w, int h, HDC hsrc, int sx, int sy, int sw, int sh, DWORD rop)
{
    uint32_t code = (rop >> 16) & 0xFF;
    ctx d;
    int ok = ctx_init(&d, hdst);
    if (ok < 0) return FALSE;
    if (!ok) return TRUE;
    gdiobj *br = d.dc->u.dc.st.brush;
    uint32_t pat = brush_on(br) ? colorref_to_px(br->u.brush.color) : 0;
    ctx s;
    int have_src = 0;
    if (uses_src(code)) {
        int sok = ctx_init(&s, hsrc);
        if (sok < 0) return FALSE;
        if (!sok) return TRUE;
        have_src = 1;
    }
    if (!w || !h || (have_src && (!sw || !sh))) return TRUE;
    int flipx = (w < 0) != (sw < 0), flipy = (h < 0) != (sh < 0);
    if (w < 0) { x += w; w = -w; }
    if (h < 0) { y += h; h = -h; }
    if (sw < 0) { sx += sw; sw = -sw; }
    if (sh < 0) { sy += sh; sh = -sh; }
    RECT q = { x + d.dx, y + d.dy, x + d.dx + w, y + d.dy + h }, cl;
    if (!rect_and(&cl, &q, &d.cs.box)) return TRUE;

    /* a copy within one surface may overlap: copy the source rows first */
    uint32_t *tmp = NULL;
    const uint32_t *sbits = have_src ? s.v.bits : NULL;
    ptrdiff_t sstride = have_src ? s.v.stride : 0;
    int sox = have_src ? s.dx : 0, soy = have_src ? s.dy : 0;
    if (have_src && s.v.bits == d.v.bits) {
        ptrdiff_t as = sstride < 0 ? -sstride : sstride;
        size_t n = (size_t)s.v.h * (size_t)as;
        const uint32_t *lo = sstride < 0 ? s.v.bits + (ptrdiff_t)(s.v.h - 1) * sstride : s.v.bits;
        tmp = gdi_malloc(n * 4);
        if (!tmp) return FALSE;
        memcpy(tmp, lo, n * 4);
        sbits = sstride < 0 ? tmp + (ptrdiff_t)(s.v.h - 1) * as : tmp;
    }
    for (int k = 0; k < d.cs.n; k++) {
        RECT part;
        if (!rect_and(&part, &cl, &d.cs.r[k])) continue;
        for (int yy = part.top; yy < part.bottom; yy++) {
            uint32_t *row = d.v.bits + (ptrdiff_t)yy * d.v.stride;
            int ry = yy - q.top;
            int srcy = sy + soy + (flipy ? (h - 1 - ry) : ry) * sh / h;
            for (int xx = part.left; xx < part.right; xx++) {
                uint32_t sp = 0;
                if (have_src) {
                    int rx = xx - q.left;
                    int srcx = sx + sox + (flipx ? (w - 1 - rx) : rx) * sw / w;
                    if (srcx < s.cs.box.left || srcx >= s.cs.box.right || srcy < s.cs.box.top || srcy >= s.cs.box.bottom) continue;
                    sp = sbits[(ptrdiff_t)srcy * sstride + srcx];
                }
                row[xx] = (rop3(code, pat, sp, row[xx]) & 0xFFFFFF);
            }
        }
        grow(&d.drawn, part.left, part.top, part.right, part.bottom);
    }
    gdi_free(tmp);
    ctx_done(&d);
    return TRUE;
}

GDI BOOL BitBlt(HDC hdst, int x, int y, int w, int h, HDC hsrc, int sx, int sy, DWORD rop)
{
    return StretchBlt(hdst, x, y, w, h, hsrc, sx, sy, w, h, rop);
}

GDI int SetStretchBltMode(HDC hdc, int mode) { (void)hdc; (void)mode; return 3; /* COLORONCOLOR */ }
GDI int GetStretchBltMode(HDC hdc) { (void)hdc; return 3; }

/* ---------------- bitmaps ---------------- */

static gdiobj *new_bitmap(int w, int h, int bpp)
{
    gdiobj *o = gdi_malloc(sizeof *o);
    if (!o) return NULL;
    o->type = OBJ_BITMAP;
    o->u.bitmap.w = w;
    o->u.bitmap.h = h;
    o->u.bitmap.bpp = bpp;
    o->u.bitmap.stride_bytes = ((w * bpp + 31) / 32) * 4;
    return o;
}

GDI HBITMAP CreateBitmap(int w, int h, UINT planes, UINT bpp, const void *bits)
{
    (void)planes;
    if (w < 0 || h < 0) { SetLastError(87); return NULL; }
    if (!w || !h) { w = h = 1; }
    gdiobj *o = new_bitmap(w, h, 32);
    if (!o) return NULL;
    o->u.bitmap.bits = gdi_malloc((size_t)o->u.bitmap.stride_bytes * h);
    o->u.bitmap.owns = 1;
    if (!o->u.bitmap.bits) { gdi_free(o); return NULL; }
    uint32_t *dst = o->u.bitmap.bits;
    if (bits && bpp == 32) {
        memcpy(dst, bits, (size_t)w * h * 4);
    } else if (bits && bpp == 1) {                    /* monochrome: rows padded to 16 bits */
        int sstride = ((w + 15) / 16) * 2;
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
                dst[y * w + x] = (((const uint8_t *)bits)[y * sstride + x / 8] >> (7 - x % 8)) & 1 ? 0x00FFFFFF : 0;
    } else {
        for (int i = 0; i < w * h; i++) dst[i] = 0;
    }
    HANDLE r = gdi_alloc(o);
    if (!r) { gdi_free(o->u.bitmap.bits); gdi_free(o); }
    return r;
}

GDI HBITMAP CreateCompatibleBitmap(HDC hdc, int w, int h)
{
    (void)hdc;
    return CreateBitmap(w, h, 1, 32, NULL);
}

GDI HBITMAP CreateDIBSection(HDC hdc, const BITMAPINFO *bmi, UINT usage, void **bits, HANDLE section, DWORD offset)
{
    (void)hdc; (void)usage;
    if (bits) *bits = NULL;
    if (!bmi) { SetLastError(87); return NULL; }
    const BITMAPINFOHEADER *bh = &bmi->bmiHeader;
    int w = bh->biWidth, h = bh->biHeight < 0 ? -bh->biHeight : bh->biHeight, bpp = bh->biBitCount;
    if (w <= 0 || h <= 0 || (bpp != 32 && bpp != 24 && bpp != 16 && bpp != 8 && bpp != 1)) { SetLastError(87); return NULL; }
    gdiobj *o = new_bitmap(w, h, bpp);
    if (!o) return NULL;
    SIZE_T size = (SIZE_T)o->u.bitmap.stride_bytes * h;
    PVOID mem = NULL;
    if (section) {
        /* the pixels live in the caller's section (Chromium's software output draws
         * through its own view of it): map a view at the 64K-aligned offset below */
        if (offset & 3) { gdi_free(o); SetLastError(87); return NULL; }
        LARGE_INTEGER off;
        off.QuadPart = offset & ~0xFFFFu;
        SIZE_T delta = offset & 0xFFFFu, view = size + delta;
        if (!NT_SUCCESS(NtMapViewOfSection(section, NtCurrentProcess(), &mem, 0, 0, &off, &view, 1 /* ViewShare */, 0, PAGE_READWRITE))) {
            gdi_free(o);
            SetLastError(8);
            return NULL;
        }
        o->u.bitmap.view = mem;
        o->u.bitmap.bits = (uint8_t *)mem + delta;
        o->u.bitmap.owns = 1;
        o->u.bitmap.dib = 1;
        o->u.bitmap.bottomup = bh->biHeight > 0;
        HANDLE r = gdi_alloc(o);
        if (!r) { NtUnmapViewOfSection(NtCurrentProcess(), mem); gdi_free(o); return NULL; }
        if (bits) *bits = o->u.bitmap.bits;
        return r;
    }
    if (!NT_SUCCESS(NtAllocateVirtualMemory(NtCurrentProcess(), &mem, 0, &size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE))) {
        gdi_free(o);
        SetLastError(8);
        return NULL;
    }
    o->u.bitmap.bits = mem;
    o->u.bitmap.owns = 1;
    o->u.bitmap.dib = 1;
    o->u.bitmap.bottomup = bh->biHeight > 0;          /* the caller sees the bottom row first */
    HANDLE r = gdi_alloc(o);
    if (r && bits) *bits = mem;
    return r;
}

/* DIB rows -> 32-bit pixel (one source row) */
static void dib_row(const BITMAPINFO *bmi, const uint8_t *src, int w, uint32_t *out)
{
    int bpp = bmi->bmiHeader.biBitCount;
    for (int x = 0; x < w; x++) {
        switch (bpp) {
        case 32: out[x] = (((const uint32_t *)src)[x] & 0xFFFFFF); break;
        case 24: out[x] = src[x * 3] | (src[x * 3 + 1] << 8) | ((uint32_t)src[x * 3 + 2] << 16); break;
        case 16: { uint16_t v = ((const uint16_t *)src)[x];       /* 5-5-5 */
                   out[x] = ((uint32_t)((v >> 10) & 31) * 255 / 31 << 16) | ((uint32_t)((v >> 5) & 31) * 255 / 31 << 8) | ((v & 31) * 255u / 31);
                   break; }
        case 8:  { RGBQUAD q = bmi->bmiColors[src[x]]; out[x] = ((uint32_t)q.rgbRed << 16) | (q.rgbGreen << 8) | q.rgbBlue; break; }
        case 1:  { RGBQUAD q = bmi->bmiColors[(src[x / 8] >> (7 - x % 8)) & 1]; out[x] = ((uint32_t)q.rgbRed << 16) | (q.rgbGreen << 8) | q.rgbBlue; break; }
        default: out[x] = 0;
        }
    }
}

GDI int StretchDIBits(HDC hdc, int x, int y, int w, int h, int sx, int sy, int sw, int sh,
                      const void *bits, const BITMAPINFO *bmi, UINT usage, DWORD rop)
{
    (void)usage;
    if (!bits || !bmi) return 0;
    const BITMAPINFOHEADER *bh = &bmi->bmiHeader;
    int bw = bh->biWidth, bhgt = bh->biHeight < 0 ? -bh->biHeight : bh->biHeight, topdown = bh->biHeight < 0;
    int stride = ((bw * bh->biBitCount + 31) / 32) * 4;
    ctx d;
    int ok = ctx_init(&d, hdc);
    if (ok < 0) return 0;
    if (!ok || !w || !h || !sw || !sh) return h;
    uint32_t code = (rop >> 16) & 0xFF;
    uint32_t *row = gdi_malloc((size_t)bw * 4);
    if (!row) return 0;
    int flipy = (h < 0) != (sh < 0);
    if (w < 0) { x += w; w = -w; }
    if (h < 0) { y += h; h = -h; }
    if (sw < 0) { sx += sw; sw = -sw; }
    if (sh < 0) { sy += sh; sh = -sh; }
    RECT q = { x + d.dx, y + d.dy, x + d.dx + w, y + d.dy + h }, cl;
    if (rect_and(&cl, &q, &d.cs.box)) {
        int last = -1;
        for (int k = 0; k < d.cs.n; k++) {
            RECT part;
            if (!rect_and(&part, &cl, &d.cs.r[k])) continue;
            for (int yy = part.top; yy < part.bottom; yy++) {
                int ry = yy - q.top;
                int srcy = sy + (flipy ? h - 1 - ry : ry) * sh / h;      /* DIB row counted from the top of the image */
                if (srcy < 0 || srcy >= bhgt) continue;
                int mem = topdown ? srcy : bhgt - 1 - srcy;
                if (mem != last) { dib_row(bmi, (const uint8_t *)bits + (size_t)mem * stride, bw, row); last = mem; }
                uint32_t *dst = d.v.bits + (ptrdiff_t)yy * d.v.stride;
                for (int xx = part.left; xx < part.right; xx++) {
                    int srcx = sx + (xx - q.left) * sw / w;
                    if (srcx < 0 || srcx >= bw) continue;
                    dst[xx] = (rop3(code, 0, row[srcx], dst[xx]) & 0xFFFFFF);
                }
            }
            grow(&d.drawn, part.left, part.top, part.right, part.bottom);
        }
        ctx_done(&d);
    }
    gdi_free(row);
    return h;
}

GDI int SetDIBitsToDevice(HDC hdc, int x, int y, DWORD w, DWORD h, int sx, int sy, UINT start, UINT lines,
                          const void *bits, const BITMAPINFO *bmi, UINT usage)
{
    (void)start; (void)lines;     /* bands: the whole image is passed */
    if (!bmi) return 0;
    int bh = bmi->bmiHeader.biHeight < 0 ? -bmi->bmiHeader.biHeight : bmi->bmiHeader.biHeight;
    /* sy counts from the bottom for bottom-up DIBs */
    int top = bmi->bmiHeader.biHeight < 0 ? sy : bh - sy - (int)h;
    StretchDIBits(hdc, x, y, (int)w, (int)h, sx, top, (int)w, (int)h, bits, bmi, usage, SRCCOPY);
    return (int)h;
}

/* read a 32 bpp bitmap as a DIB (32 or 24 bpp) */
GDI int GetDIBits(HDC hdc, HBITMAP hbm, UINT start, UINT lines, void *bits, BITMAPINFO *bmi, UINT usage)
{
    (void)hdc; (void)usage;
    gdiobj *b = gdi_get(hbm, OBJ_BITMAP);
    if (!b || !bmi) return 0;
    BITMAPINFOHEADER *bh = &bmi->bmiHeader;
    if (!bits) {                      /* fill in the header */
        bh->biWidth = b->u.bitmap.w;
        bh->biHeight = b->u.bitmap.h;
        bh->biPlanes = 1;
        if (!bh->biBitCount) bh->biBitCount = 32;
        bh->biCompression = BI_RGB;
        bh->biSizeImage = (DWORD)(((b->u.bitmap.w * bh->biBitCount + 31) / 32) * 4 * b->u.bitmap.h);
        return 1;
    }
    if (b->u.bitmap.bpp != 32 || (bh->biBitCount != 32 && bh->biBitCount != 24)) return 0;
    int w = b->u.bitmap.w, h = b->u.bitmap.h, topdown = bh->biHeight < 0;
    int dstride = ((w * bh->biBitCount + 31) / 32) * 4;
    UINT done = 0;
    for (UINT i = 0; i < lines && start + i < (UINT)h; i++, done++) {
        int memrow = (int)(start + i);                       /* scan line, counted from the bottom unless top-down */
        int srow = topdown ? memrow : h - 1 - memrow;
        const uint32_t *s = bmp_row(b, srow);
        uint8_t *d = (uint8_t *)bits + (size_t)i * dstride;
        for (int x = 0; x < w; x++) {
            if (bh->biBitCount == 32) ((uint32_t *)d)[x] = s[x] & 0xFFFFFF;
            else { d[x * 3] = (uint8_t)s[x]; d[x * 3 + 1] = (uint8_t)(s[x] >> 8); d[x * 3 + 2] = (uint8_t)(s[x] >> 16); }
        }
    }
    return (int)done;
}

GDI int SetDIBits(HDC hdc, HBITMAP hbm, UINT start, UINT lines, const void *bits, const BITMAPINFO *bmi, UINT usage)
{
    (void)hdc; (void)usage;
    gdiobj *b = gdi_get(hbm, OBJ_BITMAP);
    if (!b || !bits || !bmi || b->u.bitmap.bpp != 32) return 0;
    int w = b->u.bitmap.w, h = b->u.bitmap.h, topdown = bmi->bmiHeader.biHeight < 0;
    int bw = bmi->bmiHeader.biWidth;
    int sstride = ((bw * bmi->bmiHeader.biBitCount + 31) / 32) * 4;
    uint32_t *row = gdi_malloc((size_t)(bw > 0 ? bw : 1) * 4);
    if (!row) return 0;
    UINT done = 0;
    for (UINT i = 0; i < lines && start + i < (UINT)h; i++, done++) {
        int memrow = (int)(start + i);
        int drow = topdown ? memrow : h - 1 - memrow;
        dib_row(bmi, (const uint8_t *)bits + (size_t)i * sstride, bw, row);
        uint32_t *d = bmp_row(b, drow);
        for (int x = 0; x < w && x < bw; x++) d[x] = row[x];
    }
    gdi_free(row);
    return (int)done;
}

/* ---------------- private helpers for user32 (icons, layered windows) ---------------- */

/* pixels of a 32-bit bitmap: NULL if it has none or another depth */
void *WbGdiBitmapBits(HBITMAP h, int *w, int *hgt, int *stride_bytes)
{
    gdiobj *b = gdi_get(h, OBJ_BITMAP);
    if (!b || !b->u.bitmap.bits || b->u.bitmap.bpp != 32) return NULL;
    if (w) *w = b->u.bitmap.w;
    if (hgt) *hgt = b->u.bitmap.h;
    if (stride_bytes) *stride_bytes = (int)(bmp_stride(b) * 4);   /* negative for bottom-up DIBs */
    return bmp_row(b, 0);
}

/* src: premultiplied ARGB, sw x sh, top-down; stretched to (x, y, w, h) in
 * logical coordinates and blended "over" the DC's pixels */
BOOL WbGdiBlendBits(HDC hdc, int x, int y, int w, int h, const uint32_t *src, int sw, int sh)
{
    ctx c;
    int r = ctx_init(&c, hdc);
    if (r < 0) return FALSE;
    if (!r || w <= 0 || h <= 0 || sw <= 0 || sh <= 0 || !src) return TRUE;
    RECT q = { x + c.dx, y + c.dy, x + c.dx + w, y + c.dy + h }, cl;
    if (!rect_and(&cl, &q, &c.cs.box)) return TRUE;
    for (int k = 0; k < c.cs.n; k++) {
        RECT part;
        if (!rect_and(&part, &cl, &c.cs.r[k])) continue;
        for (int yy = part.top; yy < part.bottom; yy++) {
            uint32_t *row = c.v.bits + (ptrdiff_t)yy * c.v.stride;
            const uint32_t *srow = src + (size_t)((yy - q.top) * sh / h) * sw;
            for (int xx = part.left; xx < part.right; xx++) {
                uint32_t s = srow[(xx - q.left) * sw / w], a = s >> 24;
                if (!a) continue;
                if (a == 255) { row[xx] = s & 0xFFFFFF; continue; }
                uint32_t d = row[xx], ia = 255 - a;
                uint32_t rr = ((s >> 16) & 0xFF) + (((d >> 16) & 0xFF) * ia + 127) / 255;
                uint32_t gg = ((s >> 8) & 0xFF) + (((d >> 8) & 0xFF) * ia + 127) / 255;
                uint32_t bb = (s & 0xFF) + ((d & 0xFF) * ia + 127) / 255;
                row[xx] = ((rr > 255 ? 255 : rr) << 16) | ((gg > 255 ? 255 : gg) << 8) | (bb > 255 ? 255 : bb);
            }
        }
        grow(&c.drawn, part.left, part.top, part.right, part.bottom);
    }
    ctx_done(&c);
    return TRUE;
}
