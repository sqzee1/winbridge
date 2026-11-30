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

#define GDI __attribute__((used))       /* exported through gdi32.def */

/* object types: the OBJ_* values of GetObjectType */
enum { OBJ_PEN = 1, OBJ_BRUSH = 2, OBJ_DC = 3, OBJ_FONT = 6, OBJ_BITMAP = 7, OBJ_REGION = 8, OBJ_MEMDC = 10 };

typedef struct {
    uint32_t *bits;
    int w, h, stride;          /* stride in pixels */
} pixview;

typedef struct gdiobj gdiobj;

typedef struct {
    gdiobj  *pen, *brush, *font, *bitmap;
    COLORREF text_color, bk_color;
    int      bk_mode, rop2, text_align, map_mode;
    POINT    cur;
    POINT    vp_org, win_org;
    int      has_clip;
    RECT     clip;             /* user clip, device (client) coordinates */
} dcstate;

struct gdiobj {
    int      type;
    int      stock;
    HANDLE   handle;
    int      selected;         /* bitmaps: selected into a memory DC */
    union {
        struct { UINT style; int width; COLORREF color; } pen;
        struct { UINT style; COLORREF color; } brush;
        struct { LOGFONTW lf; wb_font_req req; int have_metrics; wb_font_metrics m; } font;
        struct { int w, h, bpp, stride_bytes; void *bits; int owns; int dib; } bitmap;
        struct { RECT r; } rgn;
        struct {
            int      memory;
            HWND     hwnd;
            wb_surface *surf;  /* window DC */
            int      org_x, org_y;
            RECT     base_clip;/* client area in surface coordinates (window DCs) */
            RECT     paint;    /* BeginPaint clip, client coordinates; empty = none */
            int      has_paint;
            dcstate  st;
            dcstate  saved[16];
            int      nsaved;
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

/* draw.c */
int      dc_view(gdiobj *dc, pixview *v, int *ox, int *oy, RECT *clip);
void     dc_dirty(gdiobj *dc, const RECT *r);
uint32_t colorref_to_px(COLORREF c);
COLORREF px_to_colorref(uint32_t p);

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
