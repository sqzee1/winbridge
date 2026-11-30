/* text.c - fonts and text output. Glyphs come from the host (FreeType,
 * fontconfig) as an 8-bit coverage bitmap per run and are blended here
 * with the DC's text color; OPAQUE mode fills the cell with the
 * background color first.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "gdi.h"

#define TA_UPDATECP 1
#define TA_RIGHT    2
#define TA_CENTER   6
#define TA_BOTTOM   8
#define TA_BASELINE 24
#define ETO_OPAQUE  2
#define ETO_CLIPPED 4

int font_metrics(gdiobj *f, wb_font_metrics *m)
{
    if (!f->u.font.have_metrics) {
        if (!NT_SUCCESS(NtGdiWbFontMetrics(&f->u.font.req, &f->u.font.m))) {
            /* no font backend: plausible numbers so layout code still works */
            int h = f->u.font.req.height < 0 ? -f->u.font.req.height : f->u.font.req.height ? f->u.font.req.height : 16;
            memset(&f->u.font.m, 0, sizeof f->u.font.m);
            f->u.font.m.ascent = h * 4 / 5;
            f->u.font.m.descent = h - f->u.font.m.ascent;
            f->u.font.m.height = h;
            f->u.font.m.ave_char_width = h / 2;
            f->u.font.m.max_char_width = h;
            f->u.font.m.weight = 400;
        }
        f->u.font.have_metrics = 1;
    }
    *m = f->u.font.m;
    return 0;
}

static gdiobj *dc_font(HDC hdc)
{
    gdiobj *dc = gdi_get(hdc, OBJ_DC);
    return dc ? dc->u.dc.st.font : NULL;
}

static int extent(gdiobj *font, const WCHAR *s, int n, int *adv)
{
    LONG total = 0;
    if (n <= 0) return 0;
    if (!NT_SUCCESS(NtGdiWbTextExtent(&font->u.font.req, (PVOID)s, (ULONG)n, adv, &total))) {
        wb_font_metrics m;
        font_metrics(font, &m);
        for (int i = 0; i < n; i++) if (adv) adv[i] = m.ave_char_width;
        return m.ave_char_width * n;
    }
    return total;
}

GDI BOOL GetTextExtentPoint32W(HDC hdc, LPCWSTR s, int n, SIZE *size)
{
    gdiobj *f = dc_font(hdc);
    if (!f || !size || n < 0) return FALSE;
    wb_font_metrics m;
    font_metrics(f, &m);
    size->cx = extent(f, s, n, NULL);
    size->cy = m.height;
    return TRUE;
}

GDI BOOL GetTextExtentPointW(HDC hdc, LPCWSTR s, int n, SIZE *size) { return GetTextExtentPoint32W(hdc, s, n, size); }

static WCHAR *a_to_w(LPCSTR s, int n, int *outn)
{
    int len = MultiByteToWideChar(0, 0, s, n, NULL, 0);
    WCHAR *w = gdi_malloc((size_t)(len + 1) * sizeof(WCHAR));
    if (w) MultiByteToWideChar(0, 0, s, n, w, len);
    *outn = w ? len : 0;
    return w;
}

GDI BOOL GetTextExtentPoint32A(HDC hdc, LPCSTR s, int n, SIZE *size)
{
    int wn;
    WCHAR *w = a_to_w(s, n, &wn);
    BOOL r = GetTextExtentPoint32W(hdc, w, wn, size);
    gdi_free(w);
    return r;
}

GDI BOOL GetTextExtentPointA(HDC hdc, LPCSTR s, int n, SIZE *size) { return GetTextExtentPoint32A(hdc, s, n, size); }

GDI BOOL GetTextExtentExPointW(HDC hdc, LPCWSTR s, int n, int max_ext, int *fit, int *dx, SIZE *size)
{
    gdiobj *f = dc_font(hdc);
    if (!f || n < 0) return FALSE;
    int *adv = gdi_malloc((size_t)(n ? n : 1) * sizeof(int));
    if (!adv) return FALSE;
    int total = extent(f, s, n, adv), run = 0, k = 0;
    for (int i = 0; i < n; i++) {
        run += adv[i];
        if (dx) dx[i] = run;
        if (run <= max_ext) k = i + 1;
    }
    if (fit) *fit = k;
    if (size) { wb_font_metrics m; font_metrics(f, &m); size->cx = total; size->cy = m.height; }
    gdi_free(adv);
    return TRUE;
}

GDI BOOL GetTextMetricsW(HDC hdc, TEXTMETRICW *tm)
{
    gdiobj *f = dc_font(hdc);
    if (!f || !tm) return FALSE;
    wb_font_metrics m;
    font_metrics(f, &m);
    memset(tm, 0, sizeof *tm);
    tm->tmHeight = m.height;
    tm->tmAscent = m.ascent;
    tm->tmDescent = m.descent;
    tm->tmInternalLeading = m.internal_leading;
    tm->tmAveCharWidth = m.ave_char_width;
    tm->tmMaxCharWidth = m.max_char_width;
    tm->tmWeight = m.weight;
    tm->tmDigitizedAspectX = tm->tmDigitizedAspectY = 96;
    tm->tmFirstChar = 0x20;
    tm->tmLastChar = 0xFFFC;
    tm->tmDefaultChar = 0x1F;
    tm->tmBreakChar = 0x20;
    tm->tmItalic = (BYTE)m.italic;
    tm->tmUnderlined = f->u.font.lf.lfUnderline;
    tm->tmStruckOut = f->u.font.lf.lfStrikeOut;
    /* TMPF_FIXED_PITCH set means *variable* pitch (historic naming); vector, but not
     * TMPF_TRUETYPE: no SFNT tables are exposed (GetFontData), so callers must
     * use character codes, not glyph indices */
    tm->tmPitchAndFamily = (BYTE)((m.pitch_fixed ? 0 : 1) | 2 | (f->u.font.lf.lfPitchAndFamily & 0xF0));
    tm->tmCharSet = f->u.font.lf.lfCharSet;
    return TRUE;
}

GDI BOOL GetTextMetricsA(HDC hdc, TEXTMETRICA *tm)
{
    TEXTMETRICW w;
    if (!tm || !GetTextMetricsW(hdc, &w)) return FALSE;
    memcpy(tm, &w, 44);                               /* the LONG fields */
    tm->tmFirstChar = 0x20; tm->tmLastChar = 0xFF; tm->tmDefaultChar = 0x1F; tm->tmBreakChar = 0x20;
    tm->tmItalic = w.tmItalic; tm->tmUnderlined = w.tmUnderlined; tm->tmStruckOut = w.tmStruckOut;
    tm->tmPitchAndFamily = w.tmPitchAndFamily; tm->tmCharSet = w.tmCharSet;
    return TRUE;
}

GDI int GetTextFaceW(HDC hdc, int n, LPWSTR out)
{
    gdiobj *f = dc_font(hdc);
    if (!f) return 0;
    const WCHAR *face = f->u.font.lf.lfFaceName;
    int len = 0;
    while (len < 31 && face[len]) len++;
    if (!out) return len + 1;
    int c = len < n - 1 ? len : n - 1;
    for (int i = 0; i < c; i++) out[i] = face[i];
    if (n > 0) out[c] = 0;
    return c;
}

GDI int GetTextFaceA(HDC hdc, int n, LPSTR out)
{
    WCHAR w[32];
    if (!GetTextFaceW(hdc, 32, w)) return 0;
    int r = WideCharToMultiByte(0, 0, w, -1, out, n, NULL, NULL);
    return r > 0 ? r - 1 : 0;
}

static void text_grow(RECT *d, const RECT *r)
{
    if (rect_empty(d)) { *d = *r; return; }
    if (r->left < d->left) d->left = r->left;
    if (r->top < d->top) d->top = r->top;
    if (r->right > d->right) d->right = r->right;
    if (r->bottom > d->bottom) d->bottom = r->bottom;
}

GDI BOOL ExtTextOutW(HDC hdc, int x, int y, UINT opts, const RECT *rc, LPCWSTR s, UINT n, const int *dx)
{
    (void)dx;                                         /* custom spacing: not yet */
    gdiobj *dc = gdi_get(hdc, OBJ_DC);
    if (!dc) return FALSE;
    dcstate *st = &dc->u.dc.st;
    gdiobj *f = st->font;
    wb_font_metrics m;
    font_metrics(f, &m);
    if (st->text_align & TA_UPDATECP) { x = st->cur.x; y = st->cur.y; }
    int w = n ? extent(f, s, (int)n, NULL) : 0, h = m.height;

    /* reference point -> top-left of the cell */
    int left = x, top = y;
    if ((st->text_align & TA_CENTER) == TA_CENTER) left -= w / 2;
    else if (st->text_align & TA_RIGHT) left -= w;
    if ((st->text_align & TA_BASELINE) == TA_BASELINE) top -= m.ascent;
    else if (st->text_align & TA_BOTTOM) top -= h;
    if (st->text_align & TA_UPDATECP) st->cur.x = x + w;

    pixview v;
    int ox, oy;
    clipset cs;
    if (!dc_view(dc, &v, &ox, &oy, &cs)) return TRUE;
    int ddx = ox + st->vp_org.x - st->win_org.x + (int)st->xf_dx, ddy = oy + st->vp_org.y - st->win_org.y + (int)st->xf_dy;
    RECT drawn = { 0, 0, 0, 0 };

    if (rc && (opts & ETO_CLIPPED)) {
        RECT r = { rc->left + ddx, rc->top + ddy, rc->right + ddx, rc->bottom + ddy };
        clip_and_rect(&cs, &r);
    }
    uint32_t bk = colorref_to_px(st->bk_color), fg = colorref_to_px(st->text_color);
    if (rc && (opts & ETO_OPAQUE)) {
        RECT r = { rc->left + ddx, rc->top + ddy, rc->right + ddx, rc->bottom + ddy };
        for (int k = 0; k < cs.n; k++) {
            RECT x2;
            if (!rect_and(&x2, &r, &cs.r[k])) continue;
            for (int yy = x2.top; yy < x2.bottom; yy++)
                for (int xx = x2.left; xx < x2.right; xx++) v.bits[(ptrdiff_t)yy * v.stride + xx] = bk;
            text_grow(&drawn, &x2);
        }
    }
    if (n && w > 0 && h > 0) {
        RECT cell = { left + ddx, top + ddy, left + ddx + w, top + ddy + h }, vis;
        if (rect_and(&vis, &cell, &cs.box)) {
            uint8_t *cov = gdi_malloc((size_t)w * h);
            int have = cov && NT_SUCCESS(NtGdiWbTextRender(&f->u.font.req, (PVOID)s, n, cov, (ULONG)w, (ULONG)h));
            uint32_t fr = (fg >> 16) & 0xFF, fgc = (fg >> 8) & 0xFF, fb = fg & 0xFF;
            for (int k = 0; k < cs.n; k++) {
                RECT part;
                if (!rect_and(&part, &vis, &cs.r[k])) continue;
                for (int yy = part.top; yy < part.bottom; yy++) {
                    uint32_t *row = v.bits + (ptrdiff_t)yy * v.stride;
                    const uint8_t *crow = have ? cov + (size_t)(yy - cell.top) * w : NULL;
                    for (int xx = part.left; xx < part.right; xx++) {
                        uint32_t d = st->bk_mode == OPAQUE ? bk : row[xx];
                        uint32_t a = crow ? crow[xx - cell.left] : 0;
                        if (a) {
                            uint32_t dr, dg, db;
                            dr = (uint32_t)((int)((d >> 16) & 0xFF) + (((int)fr - (int)((d >> 16) & 0xFF)) * (int)a) / 255);
                            dg = (uint32_t)((int)((d >> 8) & 0xFF) + (((int)fgc - (int)((d >> 8) & 0xFF)) * (int)a) / 255);
                            db = (uint32_t)((int)(d & 0xFF) + (((int)fb - (int)(d & 0xFF)) * (int)a) / 255);
                            d = (dr << 16) | (dg << 8) | db;
                        }
                        row[xx] = d;
                    }
                }
                text_grow(&drawn, &part);
            }
            gdi_free(cov);
        }
    }
    dc_dirty(dc, &drawn);
    return TRUE;
}

GDI BOOL TextOutW(HDC hdc, int x, int y, LPCWSTR s, int n)
{
    return ExtTextOutW(hdc, x, y, 0, NULL, s, n < 0 ? 0 : (UINT)n, NULL);
}

GDI BOOL ExtTextOutA(HDC hdc, int x, int y, UINT opts, const RECT *rc, LPCSTR s, UINT n, const int *dx)
{
    int wn;
    WCHAR *w = a_to_w(s, (int)n, &wn);
    BOOL r = ExtTextOutW(hdc, x, y, opts, rc, w, (UINT)wn, dx);
    gdi_free(w);
    return r;
}

GDI BOOL TextOutA(HDC hdc, int x, int y, LPCSTR s, int n)
{
    return ExtTextOutA(hdc, x, y, 0, NULL, s, n < 0 ? 0 : (UINT)n, NULL);
}

GDI BOOL GetCharWidth32W(HDC hdc, UINT first, UINT last, int *out)
{
    gdiobj *f = dc_font(hdc);
    if (!f || !out || last < first || last - first > 65535) return FALSE;
    for (UINT c = first; c <= last; c++) {
        WCHAR w = (WCHAR)c;
        out[c - first] = extent(f, &w, 1, NULL);
    }
    return TRUE;
}

GDI BOOL GetCharWidthW(HDC hdc, UINT first, UINT last, int *out) { return GetCharWidth32W(hdc, first, last, out); }
