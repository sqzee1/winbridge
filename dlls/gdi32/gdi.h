/* gdi.h - internal header of WinBridge gdi32.dll.
 *
 * GDI objects live in this DLL (a per-process handle table, like the
 * handle table Windows keeps in user mode for GDI). Everything is drawn in
 * 32-bit BGRX: window DCs draw straight into the host's surface of the
 * top-level window (wb_surface, shared memory in this process) and add to
 * its dirty rectangle; memory DCs draw into their selected bitmap.
 * Text comes from the host (FreeType) as coverage bitmaps.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef WB_GDI_H
#define WB_GDI_H

#include "wb/ntdllapi.h"
#include "wb/usertypes.h"
#include "wb/rgnops.h"

#define GDI __attribute__((used))       /* exported through gdi32.def */

_Static_assert(sizeof(RECT) == sizeof(wb_rect), "RECT is a wb_rect");
#define WR(p) ((wb_rect *)(p))
#define CWR(p) ((const wb_rect *)(p))

/* the effective clip of a drawing call: device coordinates, y-x banded */
#define MAX_CLIP 64
typedef struct {
    RECT  box;                 /* bounding box; empty = nothing visible */
    int   n;
    RECT *r;                   /* local, or the DC's buffer when it does not fit */
    RECT  local[MAX_CLIP];
} clipset;

/* object types: the OBJ_* values of GetObjectType */
enum { OBJ_PEN = 1, OBJ_BRUSH = 2, OBJ_DC = 3, OBJ_FONT = 6, OBJ_BITMAP = 7, OBJ_REGION = 8, OBJ_MEMDC = 10 };

typedef struct {
    uint32_t *bits;
    int w, h;
    ptrdiff_t stride;          /* in pixels; negative for bottom-up bitmaps */
} pixview;

typedef struct gdiobj gdiobj;

typedef struct {
    gdiobj  *pen, *brush, *font, *bitmap;
    COLORREF text_color, bk_color;
    int      bk_mode, rop2, text_align, map_mode;
    POINT    cur;
    POINT    vp_org, win_org;
    int      has_clip;
    int      nclip;
    RECT    *clip;             /* user clip (heap, owned by this state), device (client) coordinates */
    int      graphics_mode, poly_fill;
    float    xf_m11, xf_m22, xf_dx, xf_dy;   /* world transform (GM_ADVANCED): scale + translation */
} dcstate;

/* a path being built (BeginPath..EndPath) or ready to use: polygons in client coordinates */
typedef struct {
    int    state;              /* 0 none, 1 open, 2 closed (ready) */
    int    n, cap;
    POINT *pts;
    int    nfig;
    int    fig[64];            /* end index (exclusive) of each figure */
    uint64_t closed;           /* bit f: figure f is closed */
} gdipath;

struct gdiobj {
    int      type;
    int      stock;
    HANDLE   handle;
    int      selected;         /* bitmaps: selected into a memory DC */
    union {
        struct { UINT style; int width; COLORREF color; } pen;
        struct { UINT style; COLORREF color; } brush;
        struct { LOGFONTW lf; wb_font_req req; int have_metrics; wb_font_metrics m; } font;
        struct { int w, h, bpp, stride_bytes; void *bits; int owns; int dib; int bottomup; void *view; } bitmap;   /* bottomup: row 0 is last in memory; view: mapped section */
        struct { int n; RECT *r; } rgn;          /* y-x banded rectangles (heap); n = 0: empty */
        struct {
            int      memory;
            HWND     hwnd;
            wb_surface *surf;  /* window DC */
            int      org_x, org_y;
            int      nbase;
            RECT    *base;     /* visible region in surface coordinates (window DCs, heap) */
            RECT     paint;    /* BeginPaint clip, client coordinates; empty = none */
            int      has_paint;
            uint32_t layout;   /* wb_surface.layout when surf/org/base were read */
            dcstate  st;
            dcstate  saved[16];
            int      nsaved;
            gdipath  path;
            RECT    *cbuf;     /* clip lists longer than MAX_CLIP (dc_view) */
            int      ccap;
        } dc;
    } u;
};

/* objects.c */
gdiobj *gdi_get(HANDLE h, int type);          /* type 0: any; for DCs pass OBJ_DC (memory DCs too) */
HANDLE  gdi_alloc(gdiobj *o);
void   *gdi_malloc(size_t n);
void    gdi_free(void *p);
void    gdi_lock(void);
void    gdi_unlock(void);
gdiobj *gdi_stock(int index);
int     dc_clip_combine(gdiobj *dc, const RECT *r, int n, int mode);   /* r: banded, client coordinates */
HRGN    rgn_from_rects(RECT *r, int n);                                 /* takes r (banded, heap) */

/* draw.c */
int      dc_view(gdiobj *dc, pixview *v, int *ox, int *oy, clipset *cs);
void     dc_refresh(gdiobj *dc);
void     clip_and_rect(clipset *cs, const RECT *r);
int      clip_has(const clipset *cs, int x, int y);
RECT    *rects_op(const RECT *a, int na, const RECT *b, int nb, int op, int *n);   /* heap result; NULL + n=-1 on failure */
void     dc_fill_polygon(HDC hdc, const POINT *pts, const int *ends, int nfig, int winding, uint32_t px, int use_brush);
void     dc_dirty(gdiobj *dc, const RECT *r);
uint32_t colorref_to_px(COLORREF c);
COLORREF px_to_colorref(uint32_t p);

/* path.c: recording while BeginPath is open (1 = recorded, do not draw) */
void path_moveto(HDC hdc, int x, int y);
int  path_lineto(HDC hdc, int x, int y);
int  path_polygon(HDC hdc, const POINT *pts, int n);

/* text.c */
int font_metrics(gdiobj *font, wb_font_metrics *m);

/* crt */
void *memcpy(void *d, const void *s, size_t n);
void *memset(void *d, int c, size_t n);
void *memmove(void *d, const void *s, size_t n);

/* kernel32 / user-visible helpers we call */
void   SetLastError(DWORD e);
int    MultiByteToWideChar(UINT cp, DWORD flags, LPCSTR src, int len, LPWSTR dst, int cap);
int    WideCharToMultiByte(UINT cp, DWORD flags, LPCWSTR src, int len, LPSTR dst, int cap, LPCSTR def, LPBOOL used);

/* row y of a bitmap (top-down view), stride in pixels (negative when bottom-up) */
static inline ptrdiff_t bmp_stride(const gdiobj *b) { return b->u.bitmap.bottomup ? -(ptrdiff_t)(b->u.bitmap.stride_bytes / 4) : b->u.bitmap.stride_bytes / 4; }
static inline uint32_t *bmp_row(const gdiobj *b, int y)
{
    int r = b->u.bitmap.bottomup ? b->u.bitmap.h - 1 - y : y;
    return (uint32_t *)((uint8_t *)b->u.bitmap.bits + (ptrdiff_t)r * b->u.bitmap.stride_bytes);
}

static inline int rect_empty(const RECT *r) { return r->left >= r->right || r->top >= r->bottom; }
static inline int rect_and(RECT *d, const RECT *a, const RECT *b)
{
    d->left = a->left > b->left ? a->left : b->left;
    d->top = a->top > b->top ? a->top : b->top;
    d->right = a->right < b->right ? a->right : b->right;
    d->bottom = a->bottom < b->bottom ? a->bottom : b->bottom;
    if (rect_empty(d)) { d->left = d->top = d->right = d->bottom = 0; return 0; }
    return 1;
}

#endif
