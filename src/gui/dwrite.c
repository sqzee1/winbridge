/* dwrite.c - the host side of dwrite.dll (WB_UNIX_DWRITE, see
 * wb/dwriteinfo.h): the fontconfig font list, FreeType faces on memory the
 * DLL owns, glyph indices and design metrics, outlines and coverage
 * bitmaps. One mutex: FreeType faces are not thread safe.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "gui.h"
#include "wb/dwriteinfo.h"

#include <fontconfig/fontconfig.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H
#include FT_TRUETYPE_TABLES_H
#include FT_SYNTHESIS_H
#include FT_BITMAP_H
#include FT_FONT_FORMATS_H
#include FT_GLYPH_H
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static pthread_mutex_t dw_lock = PTHREAD_MUTEX_INITIALIZER;
static FT_Library lib;
static int lib_ok = -1;

static int ensure(void)
{
    if (lib_ok < 0) lib_ok = FT_Init_FreeType(&lib) == 0 && FcInit() ? 1 : 0;
    return lib_ok;
}

/* fontconfig weight/slant/width -> DWrite */
static uint16_t dw_weight(int w)
{
    return (uint16_t)FcWeightToOpenType(w);
}

static uint8_t dw_stretch(int w)
{
    if (w <= FC_WIDTH_ULTRACONDENSED) return 1;
    if (w <= FC_WIDTH_EXTRACONDENSED) return 2;
    if (w <= FC_WIDTH_CONDENSED) return 3;
    if (w <= FC_WIDTH_SEMICONDENSED) return 4;
    if (w <= FC_WIDTH_NORMAL) return 5;
    if (w <= FC_WIDTH_SEMIEXPANDED) return 6;
    if (w <= FC_WIDTH_EXPANDED) return 7;
    if (w <= FC_WIDTH_EXTRAEXPANDED) return 8;
    return 9;
}

static void fill_entry(FcPattern *p, wb_dw_entry *e)
{
    FcChar8 *s;
    int i;
    memset(e, 0, sizeof *e);
    if (FcPatternGetString(p, FC_FAMILY, 0, &s) == FcResultMatch) snprintf(e->family, sizeof e->family, "%s", s);
    if (FcPatternGetString(p, FC_STYLE, 0, &s) == FcResultMatch) snprintf(e->style_name, sizeof e->style_name, "%s", s);
    if (FcPatternGetString(p, FC_FILE, 0, &s) == FcResultMatch) snprintf(e->path, sizeof e->path, "%s", s);
    e->index = FcPatternGetInteger(p, FC_INDEX, 0, &i) == FcResultMatch ? (uint32_t)(i & 0xFFFF) : 0;
    e->weight = FcPatternGetInteger(p, FC_WEIGHT, 0, &i) == FcResultMatch ? dw_weight(i) : 400;
    e->style = FcPatternGetInteger(p, FC_SLANT, 0, &i) == FcResultMatch
               ? (i >= FC_SLANT_OBLIQUE ? 1 : i >= FC_SLANT_ITALIC ? 2 : 0) : 0;
    if (FcPatternGetInteger(p, FC_SLANT, 0, &i) == FcResultMatch && i == FC_SLANT_ITALIC) e->style = 2;
    e->stretch = FcPatternGetInteger(p, FC_WIDTH, 0, &i) == FcResultMatch ? dw_stretch(i) : 5;
}

/* scalable fonts only (DirectWrite has no bitmap fonts), one entry per
 * (file, index) */
static int do_list(wb_dw_list *l)
{
    FcPattern *pat = FcPatternCreate();
    FcPatternAddBool(pat, FC_SCALABLE, FcTrue);
    FcObjectSet *os = FcObjectSetBuild(FC_FAMILY, FC_STYLE, FC_FILE, FC_INDEX, FC_WEIGHT, FC_SLANT, FC_WIDTH,
                                       FC_FONTFORMAT, (char *)0);
    FcFontSet *set = FcFontList(NULL, pat, os);
    FcObjectSetDestroy(os);
    FcPatternDestroy(pat);
    uint32_t n = 0;
    for (int i = 0; set && i < set->nfont; i++) {
        FcChar8 *fmt;
        if (FcPatternGetString(set->fonts[i], FC_FONTFORMAT, 0, &fmt) == FcResultMatch &&
            strcmp((const char *)fmt, "TrueType") && strcmp((const char *)fmt, "CFF")) continue;
        wb_dw_entry e;
        fill_entry(set->fonts[i], &e);
        if (!e.family[0] || !e.path[0]) continue;
        if (l->entries && n < l->cap) l->entries[n] = e;
        n++;
    }
    if (set) FcFontSetDestroy(set);
    l->count = n;
    return 0;
}

static void face_metrics(FT_Face f, wb_dw_face *o)
{
    TT_OS2 *os2 = FT_Get_Sfnt_Table(f, FT_SFNT_OS2);
    TT_HoriHeader *hh = FT_Get_Sfnt_Table(f, FT_SFNT_HHEA);
    TT_Postscript *post = FT_Get_Sfnt_Table(f, FT_SFNT_POST);
    o->units_per_em = f->units_per_EM ? f->units_per_EM : 1000;
    o->glyph_count = (uint16_t)(f->num_glyphs > 0xFFFF ? 0xFFFF : f->num_glyphs);
    /* DWrite prefers OS/2 win metrics, like GDI */
    if (os2 && os2->version != 0xFFFF && (os2->usWinAscent || os2->usWinDescent)) {
        o->ascent = (int16_t)os2->usWinAscent;
        o->descent = (int16_t)os2->usWinDescent;
        o->line_gap = 0;
        if (hh) {
            int gap = hh->Ascender - hh->Descender + hh->Line_Gap - (os2->usWinAscent + os2->usWinDescent);
            o->line_gap = (int16_t)(gap > 0 ? gap : 0);
        }
    } else {
        o->ascent = f->ascender;
        o->descent = (int16_t)-f->descender;
        o->line_gap = (int16_t)(f->height - f->ascender + f->descender);
    }
    o->cap_height = os2 && os2->version >= 2 && os2->sCapHeight ? os2->sCapHeight : (int16_t)(o->ascent * 7 / 10);
    o->x_height = os2 && os2->version >= 2 && os2->sxHeight ? os2->sxHeight : (int16_t)(o->ascent / 2);
    o->underline_pos = post ? post->underlinePosition : (int16_t)(-o->units_per_em / 10);
    o->underline_thick = post && post->underlineThickness ? post->underlineThickness : (int16_t)(o->units_per_em / 20);
    o->strike_pos = os2 ? os2->yStrikeoutPosition : (int16_t)(o->x_height / 2);
    o->strike_thick = os2 && os2->yStrikeoutSize ? os2->yStrikeoutSize : o->underline_thick;
    o->bbox[0] = (int16_t)f->bbox.xMin;
    o->bbox[1] = (int16_t)f->bbox.yMin;
    o->bbox[2] = (int16_t)f->bbox.xMax;
    o->bbox[3] = (int16_t)f->bbox.yMax;
    o->is_fixed = FT_IS_FIXED_WIDTH(f) ? 1 : 0;
    o->has_vertical = FT_HAS_VERTICAL(f) ? 1 : 0;
    o->is_sfnt = FT_IS_SFNT(f) ? 1 : 0;
    const char *fmt = FT_Get_Font_Format(f);
    o->is_cff = fmt && !strcmp(fmt, "CFF") ? 1 : 0;
    o->weight = os2 && os2->version != 0xFFFF && os2->usWeightClass ? os2->usWeightClass : (f->style_flags & FT_STYLE_FLAG_BOLD ? 700 : 400);
    o->stretch = (uint8_t)(os2 && os2->version != 0xFFFF && os2->usWidthClass >= 1 && os2->usWidthClass <= 9 ? os2->usWidthClass : 5);
    o->style = (f->style_flags & FT_STYLE_FLAG_ITALIC) ? 2 : 0;
    if (o->style && f->style_name && (strstr(f->style_name, "Oblique") || strstr(f->style_name, "Slanted"))) o->style = 1;
    snprintf(o->family, sizeof o->family, "%s", f->family_name ? f->family_name : "");
    snprintf(o->style_name, sizeof o->style_name, "%s", f->style_name ? f->style_name : "Regular");
    const char *ps = FT_Get_Postscript_Name(f);
    snprintf(o->postscript, sizeof o->postscript, "%s", ps ? ps : "");
}

static int do_open(wb_dw_face *p)
{
    FT_Face f;
    if (FT_New_Memory_Face(lib, p->data, (FT_Long)p->size, (FT_Long)p->index, &f)) return -1;
    p->handle = (uint64_t)(uintptr_t)f;
    face_metrics(f, p);
    return 0;
}

static FT_Face face_of(uint64_t h) { return (FT_Face)(uintptr_t)h; }

static int do_indices(wb_dw_indices *p)
{
    FT_Face f = face_of(p->handle);
    for (uint32_t i = 0; i < p->count; i++) {
        FT_UInt g = FT_Get_Char_Index(f, p->codepoints[i]);
        p->glyphs[i] = (uint16_t)(g > 0xFFFF ? 0 : g);
    }
    return 0;
}

static int do_gmetrics(wb_dw_gmetrics *p)
{
    FT_Face f = face_of(p->handle);
    TT_OS2 *os2 = FT_Get_Sfnt_Table(f, FT_SFNT_OS2);
    int asc = os2 && os2->version != 0xFFFF && os2->usWinAscent ? os2->usWinAscent : f->ascender;
    int desc = os2 && os2->version != 0xFFFF && os2->usWinDescent ? os2->usWinDescent : -f->descender;
    for (uint32_t i = 0; i < p->count; i++) {
        wb_dw_glyph_metrics *m = &p->out[i];
        memset(m, 0, sizeof *m);
        if (FT_Load_Glyph(f, p->glyphs[i], FT_LOAD_NO_SCALE | FT_LOAD_NO_HINTING | FT_LOAD_IGNORE_TRANSFORM)) continue;
        FT_Glyph_Metrics *g = &f->glyph->metrics;
        m->advance_width = (uint32_t)g->horiAdvance;
        m->left_bearing = (int32_t)g->horiBearingX;
        m->right_bearing = (int32_t)(g->horiAdvance - g->horiBearingX - g->width);
        if (FT_HAS_VERTICAL(f)) {
            m->advance_height = (uint32_t)g->vertAdvance;
            m->top_bearing = (int32_t)g->vertBearingY;
        } else {
            m->advance_height = (uint32_t)(asc + desc);
            m->top_bearing = (int32_t)(asc - g->horiBearingY);
        }
        m->vertical_origin_y = asc;
        m->bottom_bearing = (int32_t)m->advance_height - m->top_bearing - (int32_t)g->height;
    }
    return 0;
}

/* ---- outlines: FT_Outline_Decompose into commands, y up ---- */

typedef struct { wb_dw_outline *o; int open; } dec_ctx;

static void push(dec_ctx *c, uint32_t op, const FT_Vector *a, const FT_Vector *b, const FT_Vector *d)
{
    wb_dw_outline *o = c->o;
    if (o->cmds && o->count < o->cap) {
        wb_dw_cmd *k = &o->cmds[o->count];
        memset(k, 0, sizeof *k);
        k->op = op;
        const FT_Vector *v[3] = { a, b, d };
        for (int i = 0; i < 3; i++) if (v[i]) { k->pt[i * 2] = (float)v[i]->x; k->pt[i * 2 + 1] = (float)v[i]->y; }
    }
    o->count++;
}

static int dec_move(const FT_Vector *to, void *u)
{
    dec_ctx *c = u;
    if (c->open) push(c, WB_DW_CLOSE, NULL, NULL, NULL);
    push(c, WB_DW_MOVE, to, NULL, NULL);
    c->open = 1;
    return 0;
}
static int dec_line(const FT_Vector *to, void *u) { push(u, WB_DW_LINE, to, NULL, NULL); return 0; }
static int dec_conic(const FT_Vector *c1, const FT_Vector *to, void *u) { push(u, WB_DW_QUAD, c1, to, NULL); return 0; }
static int dec_cubic(const FT_Vector *c1, const FT_Vector *c2, const FT_Vector *to, void *u)
{
    push(u, WB_DW_CUBIC, c1, c2, to);
    return 0;
}

static int do_outline(wb_dw_outline *p)
{
    FT_Face f = face_of(p->handle);
    p->count = 0;
    if (FT_Load_Glyph(f, p->glyph, FT_LOAD_NO_SCALE | FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP)) return 0;
    if (f->glyph->format != FT_GLYPH_FORMAT_OUTLINE) return 0;
    static const FT_Outline_Funcs fn = { dec_move, dec_line, dec_conic, dec_cubic, 0, 0 };
    dec_ctx c = { p, 0 };
    FT_Outline_Decompose(&f->glyph->outline, &fn, &c);
    if (c.open) push(&c, WB_DW_CLOSE, NULL, NULL, NULL);
    return 0;
}

/* ---- coverage bitmaps ---- */

static int do_render(wb_dw_render *p)
{
    FT_Face f = face_of(p->handle);
    float em = p->em_px > 0 ? p->em_px : 1;
    if (FT_Set_Char_Size(f, 0, (FT_F26Dot6)(em * 64 + 0.5f), 72, 72)) return -1;
    /* the 2x2 transform comes in with y down; FreeType works y up */
    FT_Matrix m;
    m.xx = (FT_Fixed)(p->m[0] * 65536.0f);
    m.xy = (FT_Fixed)(-p->m[2] * 65536.0f);
    m.yx = (FT_Fixed)(-p->m[1] * 65536.0f);
    m.yy = (FT_Fixed)(p->m[3] * 65536.0f);
    if (p->simulations & WB_DW_SIM_OBLIQUE) {
        FT_Matrix sh = { 0x10000, 0x0366A, 0, 0x10000 };   /* ~12 degrees */
        FT_Matrix_Multiply(&m, &sh);
        m = sh;
    }
    FT_Set_Transform(f, &m, NULL);
    FT_Int32 flags = FT_LOAD_NO_BITMAP | FT_LOAD_TARGET_LIGHT;
    if (FT_Load_Glyph(f, p->glyph, flags)) { FT_Set_Transform(f, NULL, NULL); return -1; }
    FT_Set_Transform(f, NULL, NULL);
    if (p->simulations & WB_DW_SIM_BOLD) FT_GlyphSlot_Embolden(f->glyph);
    if (FT_Render_Glyph(f->glyph, p->aliased ? FT_RENDER_MODE_MONO : FT_RENDER_MODE_NORMAL)) return -1;
    FT_Bitmap *b = &f->glyph->bitmap;
    p->left = f->glyph->bitmap_left;
    p->top = -f->glyph->bitmap_top;
    p->width = (int32_t)b->width;
    p->height = (int32_t)b->rows;
    if (!p->bits) return 0;
    if ((uint64_t)b->width * b->rows > p->cap) return -1;
    for (unsigned y = 0; y < b->rows; y++) {
        const uint8_t *src = b->buffer + (ptrdiff_t)y * b->pitch;
        uint8_t *dst = p->bits + (size_t)y * b->width;
        if (b->pixel_mode == FT_PIXEL_MODE_MONO)
            for (unsigned x = 0; x < b->width; x++) dst[x] = (src[x >> 3] & (0x80 >> (x & 7))) ? 255 : 0;
        else
            memcpy(dst, src, b->width);
    }
    return 0;
}

/* ---- fallback: the best installed font that has the character ---- */

static int do_fallback(wb_dw_fallback *p)
{
    FcPattern *pat = FcPatternCreate();
    if (p->family[0]) FcPatternAddString(pat, FC_FAMILY, (const FcChar8 *)p->family);
    FcCharSet *cs = FcCharSetCreate();
    FcCharSetAddChar(cs, p->codepoint);
    FcPatternAddCharSet(pat, FC_CHARSET, cs);
    FcPatternAddBool(pat, FC_SCALABLE, FcTrue);
    FcPatternAddInteger(pat, FC_WEIGHT, FcWeightFromOpenType(p->weight ? p->weight : 400));
    FcPatternAddInteger(pat, FC_SLANT, p->style == 2 ? FC_SLANT_ITALIC : p->style == 1 ? FC_SLANT_OBLIQUE : FC_SLANT_ROMAN);
    FcConfigSubstitute(NULL, pat, FcMatchPattern);
    FcDefaultSubstitute(pat);
    FcResult r;
    FcFontSet *set = FcFontSort(NULL, pat, FcTrue, NULL, &r);
    int ok = -1;
    for (int i = 0; set && i < set->nfont && ok; i++) {
        FcCharSet *fcs;
        if (FcPatternGetCharSet(set->fonts[i], FC_CHARSET, 0, &fcs) != FcResultMatch) continue;
        if (!FcCharSetHasChar(fcs, p->codepoint)) continue;
        FcChar8 *file;
        int idx = 0;
        if (FcPatternGetString(set->fonts[i], FC_FILE, 0, &file) != FcResultMatch) continue;
        FcPatternGetInteger(set->fonts[i], FC_INDEX, 0, &idx);
        snprintf(p->path, sizeof p->path, "%s", file);
        p->index = (uint32_t)(idx & 0xFFFF);
        ok = 0;
    }
    if (set) FcFontSetDestroy(set);
    FcCharSetDestroy(cs);
    FcPatternDestroy(pat);
    return ok;
}

int wb_dwrite_call(uint32_t func, void *params)
{
    if (!params) return -1;
    pthread_mutex_lock(&dw_lock);
    int r = -1;
    if (ensure()) {
        switch (func) {
        case WB_DW_LIST:          r = do_list(params); break;
        case WB_DW_FACE_OPEN:     r = do_open(params); break;
        case WB_DW_FACE_CLOSE:    FT_Done_Face(face_of(((wb_dw_face *)params)->handle)); r = 0; break;
        case WB_DW_GLYPH_INDICES: r = do_indices(params); break;
        case WB_DW_GLYPH_METRICS: r = do_gmetrics(params); break;
        case WB_DW_GLYPH_OUTLINE: r = do_outline(params); break;
        case WB_DW_GLYPH_RENDER:  r = do_render(params); break;
        case WB_DW_FALLBACK:      r = do_fallback(params); break;
        }
    }
    pthread_mutex_unlock(&dw_lock);
    return r;
}
