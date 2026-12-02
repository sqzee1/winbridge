/* dwriteinfo.h - dwrite.dll <-> host (NtWbUnixCall lib WB_UNIX_DWRITE).
 *
 * dwrite.dll owns the font file bytes (a mapped file or a stream the app
 * gave it) and hands the host a pointer into its own address space; the
 * host opens a FreeType face on that memory and answers glyph questions in
 * design units, renders coverage bitmaps and decomposes outlines. The
 * system collection comes from fontconfig: family, style and the unix
 * path, which dwrite.dll opens as Z:\path.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef WB_DWRITEINFO_H
#define WB_DWRITEINFO_H

#include <stdint.h>

#define WB_UNIX_DWRITE 10

enum {
    WB_DW_LIST = 1,          /* wb_dw_list */
    WB_DW_FACE_OPEN,         /* wb_dw_face */
    WB_DW_FACE_CLOSE,        /* wb_dw_face (handle) */
    WB_DW_GLYPH_INDICES,     /* wb_dw_indices */
    WB_DW_GLYPH_METRICS,     /* wb_dw_gmetrics */
    WB_DW_GLYPH_OUTLINE,     /* wb_dw_outline */
    WB_DW_GLYPH_RENDER,      /* wb_dw_render */
    WB_DW_FALLBACK,          /* wb_dw_fallback */
};

typedef struct {
    uint16_t weight;         /* 100..950 */
    uint8_t  style;          /* 0 normal, 1 oblique, 2 italic */
    uint8_t  stretch;        /* 1..9 */
    uint32_t index;          /* face index in the file */
    char     family[64];     /* UTF-8 */
    char     style_name[64];
    char     path[256];      /* unix path */
} wb_dw_entry;

typedef struct {
    wb_dw_entry *entries;    /* NULL: just count */
    uint32_t     cap;
    uint32_t     count;      /* out: all entries */
} wb_dw_list;

typedef struct {
    const void *data;        /* in: font file bytes (kept alive by the caller) */
    uint64_t    size;
    uint32_t    index;
    uint64_t    handle;      /* out (in for CLOSE) */
    /* out: DWRITE_FONT_METRICS-like, design units */
    uint16_t    units_per_em, glyph_count;
    int16_t     ascent, descent, line_gap, cap_height, x_height;
    int16_t     underline_pos, underline_thick, strike_pos, strike_thick;
    int16_t     bbox[4];     /* xMin, yMin, xMax, yMax */
    uint8_t     is_fixed;
    uint8_t     has_vertical;
    uint8_t     is_sfnt;
    uint8_t     is_cff;
    uint16_t    weight;      /* OS/2 usWeightClass */
    uint8_t     style;       /* 0 normal, 1 oblique, 2 italic */
    uint8_t     stretch;     /* OS/2 usWidthClass */
    char        family[64], style_name[64], postscript[64];   /* UTF-8 */
} wb_dw_face;

typedef struct {
    uint64_t        handle;
    const uint32_t *codepoints;
    uint32_t        count;
    uint16_t       *glyphs;  /* out, 0 = missing */
} wb_dw_indices;

/* DWRITE_GLYPH_METRICS layout */
typedef struct {
    int32_t  left_bearing;
    uint32_t advance_width;
    int32_t  right_bearing;
    int32_t  top_bearing;
    uint32_t advance_height;
    int32_t  bottom_bearing;
    int32_t  vertical_origin_y;
} wb_dw_glyph_metrics;

typedef struct {
    uint64_t             handle;
    const uint16_t      *glyphs;
    uint32_t             count;
    wb_dw_glyph_metrics *out;
} wb_dw_gmetrics;

/* outline commands, design units, y up */
enum { WB_DW_MOVE = 1, WB_DW_LINE, WB_DW_QUAD, WB_DW_CUBIC, WB_DW_CLOSE };
typedef struct { uint32_t op; float pt[6]; } wb_dw_cmd;

typedef struct {
    uint64_t   handle;
    uint32_t   glyph;
    wb_dw_cmd *cmds;         /* NULL: just count */
    uint32_t   cap;
    uint32_t   count;        /* out */
} wb_dw_outline;

#define WB_DW_SIM_BOLD    1
#define WB_DW_SIM_OBLIQUE 2

typedef struct {
    uint64_t handle;
    uint32_t glyph;
    uint32_t simulations;
    uint32_t aliased;        /* 1: 1-bit, expanded to 0/255 */
    float    em_px;          /* em size in pixels */
    float    m[4];           /* 2x2 transform (m11 m12 m21 m22), y down */
    /* out: coverage, pitch = width; left/top relative to the pen, y down */
    int32_t  left, top, width, height;
    uint8_t *bits;           /* NULL: just measure */
    uint32_t cap;
} wb_dw_render;

typedef struct {
    uint32_t codepoint;
    uint16_t weight;
    uint8_t  style;
    char     family[64];     /* preferred, may be empty */
    char     path[256];      /* out */
    uint32_t index;          /* out */
} wb_dw_fallback;

#endif
