/* text.c - font matching (fontconfig) and glyph rasterization (FreeType)
 * for gdi32 text: metrics, advance widths and 8-bit coverage bitmaps.
 *
 * LOGFONT heights: negative = em (character) height, positive = cell height
 * (ascent + descent), 0 = default cell height of 16 pixels.
 * Faces are cached by file; sizes are set per request (one mutex, so the
 * shared FT_Face is never used by two threads at once).
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "gui.h"

#include <fontconfig/fontconfig.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_SYNTHESIS_H
#include <pthread.h>
#include <stdio.h>
#include <strings.h>
#include <stdlib.h>
#include <string.h>

#define MAX_FACES 32

typedef struct {
    char    key[160];          /* family|weight|italic|fixed */
    FT_Face face;
    int     synth_bold;
    char    family[64];
} cached_face;

static pthread_mutex_t text_lock = PTHREAD_MUTEX_INITIALIZER;
static FT_Library ft;
static int ft_ok = -1;
static cached_face faces[MAX_FACES];
static int nfaces;

static int ensure_ft(void)
{
    if (ft_ok < 0) ft_ok = FT_Init_FreeType(&ft) == 0 && FcInit() ? 1 : 0;
    return ft_ok;
}

/* GDI's generic names -> fontconfig families */
static const char *family_for(const wb_font_req *r)
{
    const char *f = r->face;
    if (!f[0] || !strcasecmp(f, "System") || !strcasecmp(f, "MS Shell Dlg") || !strcasecmp(f, "MS Shell Dlg 2") ||
        !strcasecmp(f, "MS Sans Serif") || !strcasecmp(f, "Segoe UI") || !strcasecmp(f, "Tahoma") || !strcasecmp(f, "Arial"))
        return r->fixed ? "monospace" : "sans-serif";
    if (!strcasecmp(f, "Courier") || !strcasecmp(f, "Courier New") || !strcasecmp(f, "Consolas") ||
        !strcasecmp(f, "Lucida Console") || !strcasecmp(f, "Fixedsys") || !strcasecmp(f, "Terminal"))
        return "monospace";
    if (!strcasecmp(f, "Times New Roman") || !strcasecmp(f, "Georgia")) return "serif";
    return f;
}

static cached_face *get_face(const wb_font_req *r)
{
    char key[160];
    const char *fam = family_for(r);
    snprintf(key, sizeof key, "%s|%d|%d|%d", fam, r->weight >= 600, r->italic != 0, r->fixed != 0);
    for (int i = 0; i < nfaces; i++) if (!strcmp(faces[i].key, key)) return &faces[i];

    FcPattern *pat = FcPatternCreate();
    FcPatternAddString(pat, FC_FAMILY, (const FcChar8 *)fam);
    FcPatternAddInteger(pat, FC_WEIGHT, r->weight >= 600 ? FC_WEIGHT_BOLD : FC_WEIGHT_REGULAR);
    FcPatternAddInteger(pat, FC_SLANT, r->italic ? FC_SLANT_ITALIC : FC_SLANT_ROMAN);
    if (r->fixed) FcPatternAddInteger(pat, FC_SPACING, FC_MONO);
    FcConfigSubstitute(NULL, pat, FcMatchPattern);
    FcDefaultSubstitute(pat);
    FcResult res;
    FcPattern *m = FcFontMatch(NULL, pat, &res);
    FcPatternDestroy(pat);
    if (!m) return NULL;
    FcChar8 *file = NULL, *family = NULL;
    int index = 0, weight = FC_WEIGHT_REGULAR;
    FcPatternGetString(m, FC_FILE, 0, &file);
    FcPatternGetString(m, FC_FAMILY, 0, &family);
    FcPatternGetInteger(m, FC_INDEX, 0, &index);
    FcPatternGetInteger(m, FC_WEIGHT, 0, &weight);
    FT_Face face = NULL;
    if (file && FT_New_Face(ft, (const char *)file, index, &face) != 0) face = NULL;
    cached_face *c = NULL;
    if (face) {
        if (nfaces == MAX_FACES) { FT_Done_Face(faces[0].face); memmove(faces, faces + 1, sizeof faces[0] * (MAX_FACES - 1)); nfaces--; }
        c = &faces[nfaces++];
        memset(c, 0, sizeof *c);
        snprintf(c->key, sizeof c->key, "%s", key);
        c->face = face;
        c->synth_bold = r->weight >= 600 && weight < FC_WEIGHT_DEMIBOLD;
        snprintf(c->family, sizeof c->family, "%s", family ? (const char *)family : "");
    }
    FcPatternDestroy(m);
    return c;
}

/* set the pixel size for the request; returns em pixels */
static int set_size(cached_face *c, const wb_font_req *r)
{
    FT_Face f = c->face;
    int h = r->height ? r->height : 16;
    int em;
    if (h < 0) em = -h;
    else {
        /* cell height = ascender - descender in design units */
        long cell = f->ascender - f->descender;
        em = cell > 0 ? (int)((long)h * f->units_per_EM / cell) : h;
        if (em < 1) em = 1;
    }
    FT_Set_Pixel_Sizes(f, 0, (FT_UInt)em);
    return em;
}

static int load(cached_face *c, uint32_t ch, int render)
{
    FT_UInt gi = FT_Get_Char_Index(c->face, ch);
    if (FT_Load_Glyph(c->face, gi, render ? FT_LOAD_DEFAULT : FT_LOAD_DEFAULT) != 0) return -1;
    if (c->synth_bold) FT_GlyphSlot_Embolden(c->face->glyph);
    if (render && FT_Render_Glyph(c->face->glyph, FT_RENDER_MODE_NORMAL) != 0) return -1;
    return 0;
}

int wb_text_metrics(const wb_font_req *r, wb_font_metrics *out)
{
    pthread_mutex_lock(&text_lock);
    cached_face *c = ensure_ft() ? get_face(r) : NULL;
    if (!c) { pthread_mutex_unlock(&text_lock); return -1; }
    int em = set_size(c, r);
    FT_Size_Metrics *m = &c->face->size->metrics;
    memset(out, 0, sizeof *out);
    out->ascent = (int)((m->ascender + 63) >> 6);
    out->descent = (int)((-m->descender + 63) >> 6);
    out->height = out->ascent + out->descent;
    out->internal_leading = out->height > em ? out->height - em : 0;
    int xw = 0;
    if (load(c, 'x', 0) == 0) xw = (int)((c->face->glyph->advance.x + 32) >> 6);
    out->ave_char_width = xw ? xw : em / 2;
    out->max_char_width = (int)((m->max_advance + 63) >> 6);
    out->weight = r->weight >= 600 ? 700 : 400;
    out->italic = r->italic != 0;
    out->pitch_fixed = FT_IS_FIXED_WIDTH(c->face) != 0;
    snprintf(out->face, sizeof out->face, "%s", c->family);
    pthread_mutex_unlock(&text_lock);
    return 0;
}

int wb_text_extent(const wb_font_req *r, const uint32_t *text, int n, int *adv)
{
    pthread_mutex_lock(&text_lock);
    cached_face *c = ensure_ft() ? get_face(r) : NULL;
    if (!c) { pthread_mutex_unlock(&text_lock); return -1; }
    set_size(c, r);
    int total = 0;
    for (int i = 0; i < n; i++) {
        int a = load(c, text[i], 0) == 0 ? (int)((c->face->glyph->advance.x + 32) >> 6) : 0;
        if (adv) adv[i] = a;
        total += a;
    }
    pthread_mutex_unlock(&text_lock);
    return total;
}

int wb_text_render(const wb_font_req *r, const uint32_t *text, int n, uint8_t *bm, int w, int h)
{
    pthread_mutex_lock(&text_lock);
    cached_face *c = ensure_ft() ? get_face(r) : NULL;
    if (!c) { pthread_mutex_unlock(&text_lock); return -1; }
    set_size(c, r);
    int ascent = (int)((c->face->size->metrics.ascender + 63) >> 6);
    memset(bm, 0, (size_t)w * h);
    int pen = 0;
    for (int i = 0; i < n; i++) {
        if (load(c, text[i], 1) != 0) continue;
        FT_GlyphSlot g = c->face->glyph;
        FT_Bitmap *b = &g->bitmap;
        int x0 = pen + g->bitmap_left, y0 = ascent - g->bitmap_top;
        for (unsigned y = 0; y < b->rows; y++) {
            int ty = y0 + (int)y;
            if (ty < 0 || ty >= h) continue;
            const uint8_t *src = b->buffer + (long)y * b->pitch;
            for (unsigned x = 0; x < b->width; x++) {
                int tx = x0 + (int)x;
                if (tx < 0 || tx >= w) continue;
                uint8_t v = src[x];
                if (v > bm[ty * w + tx]) bm[ty * w + tx] = v;
            }
        }
        pen += (int)((g->advance.x + 32) >> 6);
    }
    pthread_mutex_unlock(&text_lock);
    return 0;
}

/* installed families for EnumFontFamiliesEx: records of one flags byte
 * (bit 0 monospace) + UTF-8 family + NUL, sorted, each family once.
 * Returns the bytes the whole list needs (fills buf only if it fits). */
static int cmp_str(const void *a, const void *b) { return strcasecmp(*(char *const *)a + 1, *(char *const *)b + 1); }

int wb_font_list(char *buf, int len)
{
    pthread_mutex_lock(&text_lock);
    if (!ensure_ft()) { pthread_mutex_unlock(&text_lock); return -1; }
    FcPattern *pat = FcPatternCreate();
    FcObjectSet *os = FcObjectSetBuild(FC_FAMILY, FC_SPACING, (char *)0);
    FcFontSet *set = FcFontList(NULL, pat, os);
    FcObjectSetDestroy(os);
    FcPatternDestroy(pat);
    int n = 0, need = 0;
    char **items = set ? calloc((size_t)set->nfont + 1, sizeof *items) : NULL;
    for (int i = 0; items && i < set->nfont; i++) {
        FcChar8 *fam;
        int spacing = 0;
        if (FcPatternGetString(set->fonts[i], FC_FAMILY, 0, &fam) != FcResultMatch) continue;
        FcPatternGetInteger(set->fonts[i], FC_SPACING, 0, &spacing);
        size_t l = strlen((const char *)fam);
        if (l == 0 || l > 62) continue;
        char *it = malloc(l + 2);
        if (!it) continue;
        it[0] = (char)(spacing >= FC_MONO ? 1 : 0);
        memcpy(it + 1, fam, l + 1);
        items[n++] = it;
    }
    if (items) qsort(items, (size_t)n, sizeof *items, cmp_str);
    for (int i = 0; i < n; i++) {
        if (i && !strcasecmp(items[i] + 1, items[i - 1] + 1)) continue;
        int l = (int)strlen(items[i] + 1) + 2;
        if (need + l <= len) memcpy(buf + need, items[i], (size_t)l);
        need += l;
    }
    for (int i = 0; i < n; i++) free(items[i]);
    free(items);
    if (set) FcFontSetDestroy(set);
    pthread_mutex_unlock(&text_lock);
    return need;
}
