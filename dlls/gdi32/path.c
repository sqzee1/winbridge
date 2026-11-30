/* path.c - polygon scan conversion (ALTERNATE / WINDING), paths
 * (BeginPath .. EndPath, FillPath, StrokePath, SelectClipPath,
 * PathToRegion), Bezier flattening, the world transform and the printing
 * entry points (no printers: they fail like a missing spooler).
 *
 * Path points are kept in client coordinates (logical + viewport/window
 * origins + world translation); a device DC adds its surface origin when
 * the path is used.
 *
 * World transforms: the translation is applied everywhere coordinates are
 * mapped; scale/shear are stored and returned but not applied yet.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "gdi.h"

#define ALTERNATE 1
#define WINDING   2

/* ---------------------------------------------------------------- scan conversion */

typedef void (*span_fn)(void *ctx, int y, int x0, int x1);

typedef struct { int x, dir; } xing;

/* calls fn for every inside span of the polygons (figures closed implicitly) */
static int poly_spans(const POINT *pts, const int *ends, int nfig, int winding, span_fn fn, void *ctx)
{
    int n = nfig ? ends[nfig - 1] : 0;
    if (n < 3) return 1;
    int ymin = pts[0].y, ymax = pts[0].y;
    for (int i = 1; i < n; i++) { if (pts[i].y < ymin) ymin = pts[i].y; if (pts[i].y > ymax) ymax = pts[i].y; }
    xing *xs = gdi_malloc((size_t)n * sizeof *xs);
    if (!xs) return 0;
    for (int y = ymin; y < ymax; y++) {
        int k = 0, start = 0;
        for (int f = 0; f < nfig; f++) {
            int end = ends[f];
            for (int i = start; i < end; i++) {
                POINT a = pts[i], b = pts[i + 1 < end ? i + 1 : start];
                if (a.y == b.y) continue;
                /* pixel centres: row y covers y + 0.5 */
                long long y2 = 2LL * y + 1;
                if ((2LL * a.y <= y2 && 2LL * b.y > y2) || (2LL * b.y <= y2 && 2LL * a.y > y2)) {
                    /* x = a.x + (y2 - 2 a.y)(b.x - a.x) / 2(b.y - a.y), rounded half up */
                    long long num = (y2 - 2LL * a.y) * (b.x - a.x);
                    long long den = 2LL * (b.y - a.y);
                    if (den < 0) { num = -num; den = -den; }
                    long long q = 2 * num + den, d2 = 2 * den;
                    long long fl = q >= 0 ? q / d2 : -((-q + d2 - 1) / d2);
                    xs[k].x = a.x + (int)fl;
                    xs[k].dir = b.y > a.y ? 1 : -1;
                    k++;
                }
            }
            start = end;
        }
        for (int i = 1; i < k; i++)
            for (int j = i; j > 0 && xs[j - 1].x > xs[j].x; j--) { xing t = xs[j]; xs[j] = xs[j - 1]; xs[j - 1] = t; }
        if (winding == WINDING) {
            int w = 0;
            for (int i = 0; i + 1 < k; i++) {
                w += xs[i].dir;
                if (w && xs[i + 1].x > xs[i].x) {
                    int j = i + 1, x0 = xs[i].x;
                    /* extend through consecutive inside spans */
                    while (j < k - 1 && (w + xs[j].dir) != 0) { w += xs[j].dir; j++; }
                    if (xs[j].x > x0) fn(ctx, y, x0, xs[j].x);
                    w += xs[j].dir;
                    i = j;
                }
            }
        } else {
            for (int i = 0; i + 1 < k; i += 2) if (xs[i + 1].x > xs[i].x) fn(ctx, y, xs[i].x, xs[i + 1].x);
        }
    }
    gdi_free(xs);
    return 1;
}

/* ---------------------------------------------------------------- drawing context */

typedef struct { gdiobj *dc; pixview v; int dx, dy; clipset cs; RECT drawn; } pctx;

static void client_off(gdiobj *dc, int *x, int *y)
{
    dcstate *s = &dc->u.dc.st;
    *x = s->vp_org.x - s->win_org.x + (int)s->xf_dx;
    *y = s->vp_org.y - s->win_org.y + (int)s->xf_dy;
}

static int pctx_init(pctx *c, gdiobj *dc)
{
    int ox, oy;
    c->dc = dc;
    c->drawn = (RECT){ 0, 0, 0, 0 };
    if (!dc_view(dc, &c->v, &ox, &oy, &c->cs)) return 0;
    c->dx = ox;                                       /* path points are client coordinates */
    c->dy = oy;
    return 1;
}

static void pgrow(RECT *d, int l, int t, int r, int b)
{
    if (rect_empty(d)) { *d = (RECT){ l, t, r, b }; return; }
    if (l < d->left) d->left = l;
    if (t < d->top) d->top = t;
    if (r > d->right) d->right = r;
    if (b > d->bottom) d->bottom = b;
}

typedef struct { pctx *c; uint32_t px; } fillctx;

static void fill_span(void *p, int y, int x0, int x1)
{
    fillctx *f = p;
    pctx *c = f->c;
    y += c->dy; x0 += c->dx; x1 += c->dx;
    if (y < c->cs.box.top || y >= c->cs.box.bottom) return;
    for (int k = 0; k < c->cs.n; k++) {
        const RECT *r = &c->cs.r[k];
        if (y < r->top || y >= r->bottom) continue;
        int a = x0 > r->left ? x0 : r->left, b = x1 < r->right ? x1 : r->right;
        if (a >= b) continue;
        uint32_t *row = c->v.bits + (ptrdiff_t)y * c->v.stride;
        for (int x = a; x < b; x++) row[x] = f->px;
        pgrow(&c->drawn, a, y, b, y + 1);
    }
}

/* polygons in client coordinates */
static void fill_client(gdiobj *dc, const POINT *pts, const int *ends, int nfig, int winding, uint32_t px)
{
    pctx c;
    if (!pctx_init(&c, dc)) return;
    fillctx f = { &c, px };
    poly_spans(pts, ends, nfig, winding, fill_span, &f);
    dc_dirty(dc, &c.drawn);
}

/* exported helper (gdi.h): polygons in logical coordinates */
void dc_fill_polygon(HDC hdc, const POINT *pts, const int *ends, int nfig, int winding, uint32_t px, int use_brush)
{
    gdiobj *dc = gdi_get(hdc, OBJ_DC);
    if (!dc || !nfig) return;
    dcstate *s = &dc->u.dc.st;
    if (use_brush) {
        if (!s->brush || s->brush->u.brush.style == 1) return;
        px = colorref_to_px(s->brush->u.brush.color);
    }
    int n = ends[nfig - 1], ox, oy;
    client_off(dc, &ox, &oy);
    POINT *t = gdi_malloc((size_t)n * sizeof *t);
    if (!t) return;
    for (int i = 0; i < n; i++) t[i] = (POINT){ pts[i].x + ox, pts[i].y + oy };
    fill_client(dc, t, ends, nfig, winding, px);
    gdi_free(t);
}

/* ---------------------------------------------------------------- recording */

static int path_add(gdipath *p, int x, int y)
{
    if (p->n == p->cap) {
        int nc = p->cap ? p->cap * 2 : 64;
        POINT *np = gdi_malloc((size_t)nc * sizeof *np);
        if (!np) return 0;
        if (p->pts) { memcpy(np, p->pts, (size_t)p->n * sizeof *np); gdi_free(p->pts); }
        p->pts = np;
        p->cap = nc;
    }
    p->pts[p->n++] = (POINT){ x, y };
    return 1;
}

static int fig_start(const gdipath *p) { return p->nfig ? p->fig[p->nfig - 1] : 0; }

static void fig_end(gdipath *p, int closed)
{
    int s = fig_start(p);
    if (p->n - s < 1 || p->nfig == 64) return;
    if (p->n - s == 1) { p->n = s; return; }          /* a lone MoveTo makes no figure */
    if (closed) p->closed |= 1ULL << p->nfig;
    p->fig[p->nfig++] = p->n;
}

/* recording state of hdc's path, or NULL when not recording */
static gdipath *rec(HDC hdc, gdiobj **pdc)
{
    gdiobj *dc = gdi_get(hdc, OBJ_DC);
    if (pdc) *pdc = dc;
    return dc && dc->u.dc.path.state == 1 ? &dc->u.dc.path : NULL;
}

static POINT to_client(gdiobj *dc, int x, int y)
{
    int ox, oy;
    client_off(dc, &ox, &oy);
    return (POINT){ x + ox, y + oy };
}

void path_moveto(HDC hdc, int x, int y)
{
    gdiobj *dc;
    gdipath *p = rec(hdc, &dc);
    if (!p) return;
    fig_end(p, 0);
    POINT c = to_client(dc, x, y);
    path_add(p, c.x, c.y);
}

/* a line from the current position; 1 = recorded (do not draw) */
int path_lineto(HDC hdc, int x, int y)
{
    gdiobj *dc;
    gdipath *p = rec(hdc, &dc);
    if (!p) return 0;
    if (p->n == fig_start(p)) {
        POINT c = to_client(dc, dc->u.dc.st.cur.x, dc->u.dc.st.cur.y);
        path_add(p, c.x, c.y);
    }
    POINT c = to_client(dc, x, y);
    path_add(p, c.x, c.y);
    return 1;
}

/* a closed polygon (Polygon, Rectangle, Ellipse ...); 1 = recorded */
int path_polygon(HDC hdc, const POINT *pts, int n)
{
    gdiobj *dc;
    gdipath *p = rec(hdc, &dc);
    if (!p) return 0;
    fig_end(p, 0);
    for (int i = 0; i < n; i++) { POINT c = to_client(dc, pts[i].x, pts[i].y); path_add(p, c.x, c.y); }
    fig_end(p, 1);
    return 1;
}

GDI BOOL BeginPath(HDC hdc)
{
    gdiobj *dc = gdi_get(hdc, OBJ_DC);
    if (!dc) return FALSE;
    gdipath *p = &dc->u.dc.path;
    p->n = 0;
    p->nfig = 0;
    p->closed = 0;
    p->state = 1;
    return TRUE;
}

GDI BOOL EndPath(HDC hdc)
{
    gdipath *p = rec(hdc, NULL);
    if (!p) return FALSE;
    fig_end(p, 0);
    p->state = 2;
    return TRUE;
}

GDI BOOL AbortPath(HDC hdc)
{
    gdiobj *dc = gdi_get(hdc, OBJ_DC);
    if (!dc) return FALSE;
    dc->u.dc.path.state = 0;
    dc->u.dc.path.n = dc->u.dc.path.nfig = 0;
    return TRUE;
}

GDI BOOL CloseFigure(HDC hdc)
{
    gdiobj *dc;
    gdipath *p = rec(hdc, &dc);
    if (!p) return FALSE;
    int s = fig_start(p);
    POINT first = p->n > s ? p->pts[s] : (POINT){ 0, 0 };
    fig_end(p, 1);
    /* the current position goes back to the figure's start */
    int ox, oy;
    client_off(dc, &ox, &oy);
    dc->u.dc.st.cur = (POINT){ first.x - ox, first.y - oy };
    return TRUE;
}

GDI BOOL FlattenPath(HDC hdc) { gdiobj *dc = gdi_get(hdc, OBJ_DC); return dc && dc->u.dc.path.state == 2; }
GDI BOOL WidenPath(HDC hdc)   { return FlattenPath(hdc); }

static gdipath *ready(HDC hdc, gdiobj **pdc)
{
    gdiobj *dc = gdi_get(hdc, OBJ_DC);
    if (pdc) *pdc = dc;
    return dc && dc->u.dc.path.state == 2 ? &dc->u.dc.path : NULL;
}

static void path_discard(gdipath *p) { p->state = 0; p->n = p->nfig = 0; p->closed = 0; }

static void path_fill(gdiobj *dc, gdipath *p)
{
    dcstate *s = &dc->u.dc.st;
    if (!s->brush || s->brush->u.brush.style == 1 || !p->nfig) return;
    fill_client(dc, p->pts, p->fig, p->nfig, s->poly_fill, colorref_to_px(s->brush->u.brush.color));
}

GDI BOOL LineTo(HDC hdc, int x, int y);
GDI BOOL MoveToEx(HDC hdc, int x, int y, POINT *old);

static void path_stroke(HDC hdc, gdiobj *dc, gdipath *p)
{
    int ox, oy;
    client_off(dc, &ox, &oy);
    POINT save = dc->u.dc.st.cur;
    int start = 0;
    p->state = 0;                                     /* draw for real */
    for (int f = 0; f < p->nfig; f++) {
        int end = p->fig[f];
        MoveToEx(hdc, p->pts[start].x - ox, p->pts[start].y - oy, NULL);
        for (int i = start + 1; i < end; i++) LineTo(hdc, p->pts[i].x - ox, p->pts[i].y - oy);
        if (p->closed & (1ULL << f)) LineTo(hdc, p->pts[start].x - ox, p->pts[start].y - oy);
        start = end;
    }
    dc->u.dc.st.cur = save;
}

GDI BOOL FillPath(HDC hdc)
{
    gdiobj *dc;
    gdipath *p = ready(hdc, &dc);
    if (!p) return FALSE;
    path_fill(dc, p);
    path_discard(p);
    return TRUE;
}

GDI BOOL StrokePath(HDC hdc)
{
    gdiobj *dc;
    gdipath *p = ready(hdc, &dc);
    if (!p) return FALSE;
    path_stroke(hdc, dc, p);
    path_discard(p);
    return TRUE;
}

GDI BOOL StrokeAndFillPath(HDC hdc)
{
    gdiobj *dc;
    gdipath *p = ready(hdc, &dc);
    if (!p) return FALSE;
    path_fill(dc, p);
    path_stroke(hdc, dc, p);
    path_discard(p);
    return TRUE;
}

/* rows of spans -> banded rectangles (equal consecutive rows merged) */
typedef struct { RECT *r; int n, cap, row_start, prev_start, prev_n; int fail; } rgnbuild;

static void rb_push(rgnbuild *b, int y, int x0, int x1)
{
    if (b->fail) return;
    if (b->n == b->cap) {
        int nc = b->cap ? b->cap * 2 : 256;
        RECT *nr = gdi_malloc((size_t)nc * sizeof *nr);
        if (!nr) { b->fail = 1; return; }
        if (b->r) { memcpy(nr, b->r, (size_t)b->n * sizeof *nr); gdi_free(b->r); }
        b->r = nr;
        b->cap = nc;
    }
    /* spans of one row arrive left to right; merge touching ones */
    if (b->n > b->row_start && b->r[b->n - 1].top == y && b->r[b->n - 1].right >= x0) {
        if (x1 > b->r[b->n - 1].right) b->r[b->n - 1].right = x1;
        return;
    }
    if (b->n > b->row_start && b->r[b->row_start].top != y) {
        /* a new row: try to merge the finished row into the band above */
        int rs = b->row_start, rn = b->n - rs;
        if (b->prev_n == rn && b->r[b->prev_start].bottom == b->r[rs].top) {
            int same = 1;
            for (int i = 0; i < rn && same; i++)
                same = b->r[b->prev_start + i].left == b->r[rs + i].left && b->r[b->prev_start + i].right == b->r[rs + i].right;
            if (same) {
                for (int i = 0; i < rn; i++) b->r[b->prev_start + i].bottom = b->r[rs + i].bottom;
                b->n = rs;
                rs = b->prev_start;
            }
        }
        b->prev_start = rs;
        b->prev_n = rn;
        b->row_start = b->n;
    }
    b->r[b->n++] = (RECT){ x0, y, x1, y + 1 };
}

static void rb_span(void *p, int y, int x0, int x1) { rb_push(p, y, x0, x1); }

static RECT *path_rects(gdiobj *dc, gdipath *p, int *n)
{
    rgnbuild b;
    memset(&b, 0, sizeof b);
    b.prev_start = -1;
    poly_spans(p->pts, p->fig, p->nfig, dc->u.dc.st.poly_fill, rb_span, &b);
    rb_push(&b, 0x7FFFFFF, 0, 1);                     /* flush the last row */
    if (b.fail) { gdi_free(b.r); *n = -1; return NULL; }
    b.n--;                                            /* drop the sentinel */
    *n = b.n;
    return b.r;
}

GDI BOOL SelectClipPath(HDC hdc, int mode)
{
    gdiobj *dc;
    gdipath *p = ready(hdc, &dc);
    if (!p) return FALSE;
    int n;
    RECT *r = path_rects(dc, p, &n);
    path_discard(p);
    if (n < 0) return FALSE;
    int k = dc_clip_combine(dc, r, n, mode);
    gdi_free(r);
    return k != 0;
}

GDI HRGN PathToRegion(HDC hdc)
{
    gdiobj *dc;
    gdipath *p = ready(hdc, &dc);
    if (!p) return NULL;
    int n;
    RECT *r = path_rects(dc, p, &n);
    path_discard(p);
    if (n < 0) return NULL;
    return rgn_from_rects(r, n);
}

GDI int GetPath(HDC hdc, POINT *pts, BYTE *types, int n)
{
    gdiobj *dc;
    gdipath *p = ready(hdc, &dc);
    if (!p) return -1;
    if (!n) return p->n;
    if (n < p->n) return -1;
    int ox, oy;
    client_off(dc, &ox, &oy);
    int start = 0;
    for (int f = 0; f < p->nfig; f++) {
        for (int i = start; i < p->fig[f]; i++) {
            pts[i] = (POINT){ p->pts[i].x - ox, p->pts[i].y - oy };
            types[i] = i == start ? 6 /* PT_MOVETO */ : 2 /* PT_LINETO */;
        }
        if ((p->closed & (1ULL << f)) && p->fig[f] > start) types[p->fig[f] - 1] |= 1;   /* PT_CLOSEFIGURE */
        start = p->fig[f];
    }
    return p->n;
}

/* ---------------------------------------------------------------- polygons and Beziers */

GDI BOOL Polygon(HDC hdc, const POINT *pts, int n);
GDI BOOL Polyline(HDC hdc, const POINT *pts, int n);

GDI BOOL PolyPolygon(HDC hdc, const POINT *pts, const INT *counts, int nfig)
{
    if (!pts || !counts || nfig <= 0) return FALSE;
    if (rec(hdc, NULL)) {
        int at = 0;
        for (int f = 0; f < nfig; f++) { path_polygon(hdc, pts + at, counts[f]); at += counts[f]; }
        return TRUE;
    }
    int *ends = gdi_malloc((size_t)nfig * sizeof *ends);
    if (!ends) return FALSE;
    int total = 0;
    for (int f = 0; f < nfig; f++) { total += counts[f]; ends[f] = total; }
    gdiobj *dc = gdi_get(hdc, OBJ_DC);
    if (dc) dc_fill_polygon(hdc, pts, ends, nfig, dc->u.dc.st.poly_fill, 0, 1);
    /* outlines: each figure through Polyline, closed */
    int at = 0;
    for (int f = 0; f < nfig && dc; f++) {
        gdiobj *br = dc->u.dc.st.brush;
        dc->u.dc.st.brush = gdi_stock(5 /* NULL_BRUSH */);
        Polygon(hdc, pts + at, counts[f]);
        dc->u.dc.st.brush = br;
        at += counts[f];
    }
    gdi_free(ends);
    return TRUE;
}

GDI BOOL PolyPolyline(HDC hdc, const POINT *pts, const DWORD *counts, DWORD nfig)
{
    if (!pts || !counts) return FALSE;
    DWORD at = 0;
    for (DWORD f = 0; f < nfig; f++) { Polyline(hdc, pts + at, (int)counts[f]); at += counts[f]; }
    return TRUE;
}

/* cubic Bezier p0..p3 into up to 16 segments; appends the points after p0 */
static int bezier(POINT p0, POINT p1, POINT p2, POINT p3, POINT *out)
{
    int dx = (p0.x > p3.x ? p0.x - p3.x : p3.x - p0.x) + (p1.x > p2.x ? p1.x - p2.x : p2.x - p1.x);
    int dy = (p0.y > p3.y ? p0.y - p3.y : p3.y - p0.y) + (p1.y > p2.y ? p1.y - p2.y : p2.y - p1.y);
    int steps = (dx + dy) / 8 + 2;
    if (steps > 16) steps = 16;
    for (int i = 1; i <= steps; i++) {
        double t = (double)i / steps, u = 1 - t;
        double a = u * u * u, b = 3 * u * u * t, c = 3 * u * t * t, d = t * t * t;
        out[i - 1].x = (int)(a * p0.x + b * p1.x + c * p2.x + d * p3.x + 0.5);
        out[i - 1].y = (int)(a * p0.y + b * p1.y + c * p2.y + d * p3.y + 0.5);
    }
    return steps;
}

GDI BOOL PolyBezierTo(HDC hdc, const POINT *pts, DWORD n)
{
    gdiobj *dc = gdi_get(hdc, OBJ_DC);
    if (!dc || !pts || n % 3) return FALSE;
    POINT seg[16];
    for (DWORD i = 0; i + 2 < n; i += 3) {
        POINT p0 = dc->u.dc.st.cur;
        int k = bezier(p0, pts[i], pts[i + 1], pts[i + 2], seg);
        for (int j = 0; j < k; j++) LineTo(hdc, seg[j].x, seg[j].y);
    }
    return TRUE;
}

GDI BOOL PolyBezier(HDC hdc, const POINT *pts, DWORD n)
{
    gdiobj *dc = gdi_get(hdc, OBJ_DC);
    if (!dc || !pts || n < 1 || (n - 1) % 3) return FALSE;
    POINT save = dc->u.dc.st.cur;
    MoveToEx(hdc, pts[0].x, pts[0].y, NULL);
    BOOL r = PolyBezierTo(hdc, pts + 1, n - 1);
    if (!rec(hdc, NULL)) dc->u.dc.st.cur = save;     /* PolyBezier leaves the position alone */
    return r;
}

/* ---------------------------------------------------------------- modes and the world transform */

GDI int SetPolyFillMode(HDC hdc, int mode)
{
    gdiobj *dc = gdi_get(hdc, OBJ_DC);
    if (!dc || (mode != ALTERNATE && mode != WINDING)) return 0;
    int old = dc->u.dc.st.poly_fill;
    dc->u.dc.st.poly_fill = mode;
    return old;
}

GDI int GetPolyFillMode(HDC hdc) { gdiobj *dc = gdi_get(hdc, OBJ_DC); return dc ? dc->u.dc.st.poly_fill : 0; }

GDI int SetGraphicsMode(HDC hdc, int mode)
{
    gdiobj *dc = gdi_get(hdc, OBJ_DC);
    if (!dc || mode < 1 || mode > 2) return 0;
    int old = dc->u.dc.st.graphics_mode;
    dc->u.dc.st.graphics_mode = mode;
    return old;
}

GDI int GetGraphicsMode(HDC hdc) { gdiobj *dc = gdi_get(hdc, OBJ_DC); return dc ? dc->u.dc.st.graphics_mode : 0; }

typedef struct { float eM11, eM12, eM21, eM22, eDx, eDy; } XFORM;

GDI BOOL GetWorldTransform(HDC hdc, XFORM *x)
{
    gdiobj *dc = gdi_get(hdc, OBJ_DC);
    if (!dc || !x) return FALSE;
    dcstate *s = &dc->u.dc.st;
    *x = (XFORM){ s->xf_m11, 0, 0, s->xf_m22, s->xf_dx, s->xf_dy };
    return TRUE;
}

GDI BOOL SetWorldTransform(HDC hdc, const XFORM *x)
{
    gdiobj *dc = gdi_get(hdc, OBJ_DC);
    if (!dc || !x || dc->u.dc.st.graphics_mode != 2 /* GM_ADVANCED */) return FALSE;
    dcstate *s = &dc->u.dc.st;
    s->xf_m11 = x->eM11; s->xf_m22 = x->eM22; s->xf_dx = x->eDx; s->xf_dy = x->eDy;
    return TRUE;
}

GDI BOOL ModifyWorldTransform(HDC hdc, const XFORM *x, DWORD mode)
{
    gdiobj *dc = gdi_get(hdc, OBJ_DC);
    if (!dc) return FALSE;
    dcstate *s = &dc->u.dc.st;
    if (mode == 1 /* MWT_IDENTITY */) { s->xf_m11 = s->xf_m22 = 1; s->xf_dx = s->xf_dy = 0; return TRUE; }
    if (!x || dc->u.dc.st.graphics_mode != 2) return FALSE;
    if (mode == 2) {                                  /* MWT_LEFTMULTIPLY: x * current */
        s->xf_dx = x->eDx * s->xf_m11 + s->xf_dx;
        s->xf_dy = x->eDy * s->xf_m22 + s->xf_dy;
        s->xf_m11 *= x->eM11; s->xf_m22 *= x->eM22;
    } else if (mode == 3) {                           /* MWT_RIGHTMULTIPLY: current * x */
        s->xf_dx = s->xf_dx * x->eM11 + x->eDx;
        s->xf_dy = s->xf_dy * x->eM22 + x->eDy;
        s->xf_m11 *= x->eM11; s->xf_m22 *= x->eM22;
    } else return FALSE;
    return TRUE;
}

/* ---------------------------------------------------------------- printing: no spooler */

#define SP_ERROR (-1)

GDI int  StartDocW(HDC hdc, const void *di) { (void)hdc; (void)di; SetLastError(1801 /* ERROR_INVALID_PRINTER_NAME */); return SP_ERROR; }
GDI int  StartDocA(HDC hdc, const void *di) { return StartDocW(hdc, di); }
GDI int  EndDoc(HDC hdc) { (void)hdc; return SP_ERROR; }
GDI int  AbortDoc(HDC hdc) { (void)hdc; return SP_ERROR; }
GDI int  StartPage(HDC hdc) { (void)hdc; return SP_ERROR; }
GDI int  EndPage(HDC hdc) { (void)hdc; return SP_ERROR; }
GDI int  SetAbortProc(HDC hdc, void *proc) { (void)hdc; (void)proc; return SP_ERROR; }
GDI int  Escape(HDC hdc, int esc, int n, LPCSTR in, void *out) { (void)hdc; (void)esc; (void)n; (void)in; (void)out; return 0; }
GDI int  ExtEscape(HDC hdc, int esc, int nin, LPCSTR in, int nout, LPSTR out) { (void)hdc; (void)esc; (void)nin; (void)in; (void)nout; (void)out; return 0; }
