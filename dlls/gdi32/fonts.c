/* fonts.c - font enumeration, glyph metrics and private fonts.
 *
 * Fonts are not TrueType to callers (see GetTextMetricsW): there are no
 * SFNT tables to hand out yet, so "glyph indices" are character codes and
 * a glyph's black box is its whole cell. Families come from the host
 * (fontconfig), plus the Windows names programs ask for by name, which the
 * GUI driver maps to fontconfig's generic families.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "gdi.h"

size_t strlen(const char *s);
BOOL   GetTextExtentPoint32W(HDC hdc, LPCWSTR s, int n, SIZE *size);

static gdiobj *dc_font(HDC hdc)
{
    gdiobj *dc = gdi_get(hdc, OBJ_DC);
    return dc ? dc->u.dc.st.font : NULL;
}

static int char_advance(HDC hdc, WCHAR c)
{
    SIZE s = { 0, 0 };
    GetTextExtentPoint32W(hdc, &c, 1, &s);
    return s.cx;
}

/* ---------------- character widths and glyph metrics ---------------- */

typedef struct { int abcA; UINT abcB; int abcC; } ABC;
typedef struct { float abcfA, abcfB, abcfC; } ABCFLOAT;

GDI BOOL GetCharABCWidthsW(HDC hdc, UINT first, UINT last, ABC *out)
{
    if (!dc_font(hdc) || !out || last < first || last - first > 65535) return FALSE;
    for (UINT c = first; c <= last; c++) {
        out[c - first].abcA = 0;
        out[c - first].abcB = (UINT)char_advance(hdc, (WCHAR)c);
        out[c - first].abcC = 0;
    }
    return TRUE;
}

GDI BOOL GetCharABCWidthsI(HDC hdc, UINT first, UINT count, LPWORD glyphs, ABC *out)
{
    if (!dc_font(hdc) || !out) return FALSE;
    for (UINT i = 0; i < count; i++) {
        out[i].abcA = 0;
        out[i].abcB = (UINT)char_advance(hdc, (WCHAR)(glyphs ? glyphs[i] : first + i));
        out[i].abcC = 0;
    }
    return TRUE;
}

GDI BOOL GetCharABCWidthsFloatW(HDC hdc, UINT first, UINT last, ABCFLOAT *out)
{
    if (!dc_font(hdc) || !out || last < first || last - first > 65535) return FALSE;
    for (UINT c = first; c <= last; c++) {
        out[c - first].abcfA = 0;
        out[c - first].abcfB = (float)char_advance(hdc, (WCHAR)c);
        out[c - first].abcfC = 0;
    }
    return TRUE;
}

/* no SFNT tables to hand out (GDI_ERROR, as for a raster font) */
GDI DWORD GetFontData(HDC hdc, DWORD table, DWORD offset, LPVOID buf, DWORD size)
{
    (void)hdc; (void)table; (void)offset; (void)buf; (void)size;
    return 0xFFFFFFFFu;
}

/* only TrueType fonts have outline metrics */
GDI UINT GetOutlineTextMetricsW(HDC hdc, UINT size, LPVOID otm)
{
    (void)hdc; (void)size; (void)otm;
    return 0;
}

typedef struct { UINT gmBlackBoxX, gmBlackBoxY; POINT gmptGlyphOrigin; short gmCellIncX, gmCellIncY; } GLYPHMETRICS;

#define GGO_METRICS       0
#define GGO_BITMAP        1
#define GGO_GRAY2_BITMAP  4
#define GGO_GRAY4_BITMAP  5
#define GGO_GRAY8_BITMAP  6
#define GGO_GLYPH_INDEX   0x80
#define GGO_UNHINTED      0x100

GDI DWORD GetGlyphOutlineW(HDC hdc, UINT ch, UINT format, GLYPHMETRICS *gm, DWORD size, LPVOID buf, const void *mat2)
{
    (void)mat2;
    gdiobj *f = dc_font(hdc);
    if (!f || !gm) return 0xFFFFFFFFu;
    wb_font_metrics m;
    font_metrics(f, &m);
    WCHAR w = (WCHAR)ch;
    int adv = char_advance(hdc, w);
    int width = adv > 0 ? adv : 1, height = m.height > 0 ? m.height : 1;
    gm->gmBlackBoxX = (UINT)width;
    gm->gmBlackBoxY = (UINT)height;
    gm->gmptGlyphOrigin.x = 0;
    gm->gmptGlyphOrigin.y = m.ascent;
    gm->gmCellIncX = (short)adv;
    gm->gmCellIncY = 0;
    UINT kind = format & ~(UINT)(GGO_GLYPH_INDEX | GGO_UNHINTED);
    if (kind == GGO_METRICS) return 1;
    if (kind != GGO_BITMAP && kind != GGO_GRAY2_BITMAP && kind != GGO_GRAY4_BITMAP && kind != GGO_GRAY8_BITMAP)
        return 0xFFFFFFFFu;                          /* no outlines (GGO_NATIVE / GGO_BEZIER) */
    /* rows are DWORD aligned: 1 bit per pixel for GGO_BITMAP, a byte otherwise */
    DWORD pitch = kind == GGO_BITMAP ? (DWORD)((width + 31) / 32 * 4) : (DWORD)((width + 3) & ~3);
    DWORD need = pitch * (DWORD)height;
    if (!buf || !size) return need;
    if (size < need) return 0xFFFFFFFFu;
    uint8_t *cov = gdi_malloc((size_t)width * (size_t)height);
    if (!cov) return 0xFFFFFFFFu;
    memset(cov, 0, (size_t)width * (size_t)height);
    NtGdiWbTextRender(&f->u.font.req, &w, 1, cov, (ULONG)width, (ULONG)height);
    int levels = kind == GGO_GRAY2_BITMAP ? 4 : kind == GGO_GRAY4_BITMAP ? 16 : 64;
    uint8_t *out = buf;
    memset(out, 0, need);
    for (int y = 0; y < height; y++)
        for (int x = 0; x < width; x++) {
            uint8_t c = cov[y * width + x];
            if (kind == GGO_BITMAP) { if (c >= 128) out[y * pitch + x / 8] |= (uint8_t)(0x80 >> (x & 7)); }
            else out[y * pitch + x] = (uint8_t)((c * levels + 127) / 255);
        }
    gdi_free(cov);
    return need;
}

/* ---------------- font enumeration ---------------- */

typedef struct {
    LOGFONTW elfLogFont;
    WCHAR    elfFullName[64], elfStyle[32], elfScript[32];
} ENUMLOGFONTEXW;

typedef struct {
    TEXTMETRICW tm;
    DWORD ntmFlags;
    UINT  ntmSizeEM, ntmCellHeight, ntmAvgWidth;
    DWORD fsUsb[4], fsCsb[2];                        /* FONTSIGNATURE */
} NEWTEXTMETRICEXW;

_Static_assert(sizeof(ENUMLOGFONTEXW) == 348, "ENUMLOGFONTEXW");
_Static_assert(__builtin_offsetof(NEWTEXTMETRICEXW, ntmFlags) == 60, "NEWTEXTMETRICEXW");
_Static_assert(sizeof(NEWTEXTMETRICEXW) == 100, "NEWTEXTMETRICEXW");

typedef int (*FONTENUMPROCW)(const LOGFONTW *, const TEXTMETRICW *, DWORD, LPARAM);

#define DEFAULT_CHARSET    1
#define TRUETYPE_FONTTYPE  4

/* records like the host's: a flags byte (bit 0 monospace), the name, NUL */
static const char *const windows_families[] = {
    "\x00" "Arial", "\x00" "Courier New", "\x00" "Microsoft Sans Serif", "\x00" "MS Shell Dlg",
    "\x00" "MS Shell Dlg 2", "\x00" "Segoe UI", "\x00" "Tahoma", "\x00" "Times New Roman",
    "\x01" "Consolas", "\x01" "Lucida Console",
};

static char  *font_list;                             /* host records, fetched once */
static ULONG  font_list_len;
static volatile LONG font_list_state;                /* 0 not yet, 1 fetching, 2 done */

static void load_font_list(void)
{
    if (__atomic_load_n(&font_list_state, __ATOMIC_ACQUIRE) == 2) return;
    LONG expect = 0;
    if (!__atomic_compare_exchange_n(&font_list_state, &expect, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        while (__atomic_load_n(&font_list_state, __ATOMIC_ACQUIRE) != 2) NtYieldExecution();
        return;
    }
    ULONG need = 0;
    if (NtGdiWbFontList(NULL, 0, &need) == STATUS_BUFFER_TOO_SMALL && need) {
        char *b = gdi_malloc(need);
        if (b && NT_SUCCESS(NtGdiWbFontList(b, need, &need))) { font_list = b; font_list_len = need; }
        else gdi_free(b);
    }
    __atomic_store_n(&font_list_state, 2, __ATOMIC_RELEASE);
}

static int family_eq(const char *utf8, const WCHAR *w)
{
    WCHAR tmp[64];
    if (!MultiByteToWideChar(65001, 0, utf8, -1, tmp, 64)) return 0;
    for (int i = 0;; i++) {
        WCHAR x = tmp[i], y = w[i];
        if (x >= 'A' && x <= 'Z') x += 32;
        if (y >= 'A' && y <= 'Z') y += 32;
        if (x != y) return 0;
        if (!x) return 1;
    }
}

static int in_host_list(const char *name)
{
    WCHAR w[64];
    if (!MultiByteToWideChar(65001, 0, name, -1, w, 64)) return 0;
    for (ULONG off = 0; off < font_list_len; ) {
        const char *h = font_list + off;
        off += (ULONG)strlen(h + 1) + 2;
        if (family_eq(h + 1, w)) return 1;
    }
    return 0;
}

/* one callback for a family record; returns the callback's result */
static int enum_one(const char *rec, FONTENUMPROCW proc, LPARAM lparam)
{
    ENUMLOGFONTEXW elf;
    NEWTEXTMETRICEXW ntm;
    memset(&elf, 0, sizeof elf);
    memset(&ntm, 0, sizeof ntm);
    int fixed = rec[0] & 1;
    MultiByteToWideChar(65001, 0, rec + 1, -1, elf.elfLogFont.lfFaceName, 32);
    elf.elfLogFont.lfFaceName[31] = 0;
    elf.elfLogFont.lfHeight = 16;
    elf.elfLogFont.lfWeight = 400;
    elf.elfLogFont.lfCharSet = 0;                    /* ANSI_CHARSET */
    elf.elfLogFont.lfOutPrecision = 3;               /* OUT_STROKE_PRECIS */
    elf.elfLogFont.lfClipPrecision = 2;              /* CLIP_STROKE_PRECIS */
    elf.elfLogFont.lfQuality = 1;                    /* DRAFT_QUALITY */
    elf.elfLogFont.lfPitchAndFamily = (BYTE)(fixed ? 0x31 : 0x22);   /* FIXED|MODERN, VARIABLE|SWISS */
    memcpy(elf.elfFullName, elf.elfLogFont.lfFaceName, sizeof elf.elfLogFont.lfFaceName);
    memcpy(elf.elfStyle, u"Regular", 16);
    memcpy(elf.elfScript, u"Western", 16);
    ntm.tm.tmHeight = 16;
    ntm.tm.tmAscent = 13;
    ntm.tm.tmDescent = 3;
    ntm.tm.tmAveCharWidth = 7;
    ntm.tm.tmMaxCharWidth = 16;
    ntm.tm.tmWeight = 400;
    ntm.tm.tmDigitizedAspectX = ntm.tm.tmDigitizedAspectY = 96;
    ntm.tm.tmFirstChar = 0x20;
    ntm.tm.tmLastChar = 0xFFFC;
    ntm.tm.tmDefaultChar = 0x1F;
    ntm.tm.tmBreakChar = 0x20;
    ntm.tm.tmPitchAndFamily = (BYTE)((fixed ? 0 : 1) | 2 | (fixed ? 0x30 : 0x20));
    ntm.ntmFlags = 0x40;                             /* NTM_REGULAR */
    ntm.ntmSizeEM = 2048;
    ntm.ntmCellHeight = 16;
    ntm.ntmAvgWidth = 7;
    ntm.fsUsb[0] = 0x00000007;                       /* Basic Latin, Latin-1 Supplement, Latin Extended-A */
    ntm.fsCsb[0] = 0x00000001;                       /* code page 1252 */
    return proc(&elf.elfLogFont, &ntm.tm, TRUETYPE_FONTTYPE, lparam);
}

GDI int EnumFontFamiliesExW(HDC hdc, LOGFONTW *lf, FONTENUMPROCW proc, LPARAM lparam, DWORD flags)
{
    (void)hdc; (void)flags;
    if (!proc) return 0;
    if (lf && lf->lfCharSet != DEFAULT_CHARSET && lf->lfCharSet != 0) return 1;   /* only Western */
    const WCHAR *want = lf && lf->lfFaceName[0] ? lf->lfFaceName : NULL;
    load_font_list();
    int ret = 1;
    for (ULONG off = 0; off < font_list_len; ) {
        const char *rec = font_list + off;
        off += (ULONG)strlen(rec + 1) + 2;
        if (want && !family_eq(rec + 1, want)) continue;
        if (!(ret = enum_one(rec, proc, lparam))) return 0;
        if (want) return ret;
    }
    for (unsigned i = 0; i < sizeof windows_families / sizeof windows_families[0]; i++) {
        const char *rec = windows_families[i];
        if (in_host_list(rec + 1)) continue;
        if (want && !family_eq(rec + 1, want)) continue;
        if (!(ret = enum_one(rec, proc, lparam))) return 0;
        if (want) return ret;
    }
    return ret;
}

GDI int EnumFontFamiliesW(HDC hdc, LPCWSTR face, FONTENUMPROCW proc, LPARAM lparam)
{
    LOGFONTW lf;
    memset(&lf, 0, sizeof lf);
    lf.lfCharSet = DEFAULT_CHARSET;
    for (int i = 0; face && face[i] && i < 31; i++) lf.lfFaceName[i] = face[i];
    return EnumFontFamiliesExW(hdc, &lf, proc, lparam, 0);
}

/* ---------------- private fonts ----------------
 * Accepted but not yet usable: the host's fontconfig does not see them,
 * so text asking for them falls back to the default family. */

GDI int  AddFontResourceExW(LPCWSTR name, DWORD flags, LPVOID reserved) { (void)name; (void)flags; (void)reserved; return 1; }
GDI BOOL RemoveFontResourceExW(LPCWSTR name, DWORD flags, LPVOID reserved) { (void)name; (void)flags; (void)reserved; return TRUE; }

static LONG next_mem_font;

GDI HANDLE AddFontMemResourceEx(LPVOID data, DWORD size, LPVOID reserved, LPDWORD count)
{
    (void)reserved;
    if (!data || !size || !count) { SetLastError(ERROR_INVALID_PARAMETER); return NULL; }
    *count = 1;
    return (HANDLE)(ULONG_PTR)(0x7F000000u + (ULONG)__atomic_add_fetch(&next_mem_font, 1, __ATOMIC_RELAXED));
}

GDI BOOL RemoveFontMemResourceEx(HANDLE h) { return h != NULL; }

/* ---------------- bitmaps, layout, pixel formats ---------------- */

GDI LONG GetBitmapBits(HBITMAP hbm, LONG size, LPVOID bits)
{
    gdiobj *b = gdi_get(hbm, OBJ_BITMAP);
    if (!b) return 0;
    LONG row = (LONG)(((b->u.bitmap.w * b->u.bitmap.bpp + 15) / 16) * 2);   /* WORD aligned rows */
    LONG total = row * b->u.bitmap.h;
    if (!bits) return total;
    if (size > total) size = total;
    if (!b->u.bitmap.bits) { memset(bits, 0, (size_t)size); return size; }
    LONG copied = 0;
    for (int y = 0; y < b->u.bitmap.h && copied < size; y++) {
        LONG n = size - copied < row ? size - copied : row;
        memcpy((uint8_t *)bits + copied, bmp_row(b, y), (size_t)n);
        copied += n;
    }
    return copied;
}

/* right-to-left layouts are not supported: every DC stays left-to-right */
GDI DWORD SetLayout(HDC hdc, DWORD layout)
{
    if (!gdi_get(hdc, OBJ_DC)) return 0xFFFFFFFFu;      /* GDI_ERROR */
    (void)layout;
    return 0;
}

typedef struct {
    WORD  nSize, nVersion;
    DWORD dwFlags;
    BYTE  iPixelType, cColorBits, cRedBits, cRedShift, cGreenBits, cGreenShift, cBlueBits, cBlueShift,
          cAlphaBits, cAlphaShift, cAccumBits, cAccumRedBits, cAccumGreenBits, cAccumBlueBits, cAccumAlphaBits,
          cDepthBits, cStencilBits, cAuxBuffers, iLayerType, bReserved;
    DWORD dwLayerMask, dwVisibleMask, dwDamageMask;
} PIXELFORMATDESCRIPTOR;

_Static_assert(sizeof(PIXELFORMATDESCRIPTOR) == 40, "PIXELFORMATDESCRIPTOR");

/* one OpenGL format: RGBA8, depth 24, stencil 8, double buffered (phase 7c-5 backs it with EGL) */
GDI int DescribePixelFormat(HDC hdc, int index, UINT size, PIXELFORMATDESCRIPTOR *pfd)
{
    (void)hdc;
    if (!pfd) return 1;
    if (index != 1 || size < sizeof *pfd) { SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    memset(pfd, 0, sizeof *pfd);
    pfd->nSize = sizeof *pfd;
    pfd->nVersion = 1;
    pfd->dwFlags = 0x4 | 0x20 | 0x1 | 0x8000;        /* DRAW_TO_WINDOW | SUPPORT_OPENGL | DOUBLEBUFFER | SUPPORT_COMPOSITION */
    pfd->iPixelType = 0;                             /* PFD_TYPE_RGBA */
    pfd->cColorBits = 32;
    pfd->cRedBits = 8;   pfd->cRedShift = 16;
    pfd->cGreenBits = 8; pfd->cGreenShift = 8;
    pfd->cBlueBits = 8;  pfd->cBlueShift = 0;
    pfd->cAlphaBits = 8; pfd->cAlphaShift = 24;
    pfd->cDepthBits = 24;
    pfd->cStencilBits = 8;
    return 1;
}

GDI int ChoosePixelFormat(HDC hdc, const PIXELFORMATDESCRIPTOR *pfd)
{
    (void)hdc; (void)pfd;
    return 1;
}

/* the format set on a window, keyed by HWND (a window keeps it for life) */
#define MAX_PF_WINDOWS 64
static struct { HWND hwnd; int format; } pf_windows[MAX_PF_WINDOWS];

GDI BOOL SetPixelFormat(HDC hdc, int format, const PIXELFORMATDESCRIPTOR *pfd)
{
    (void)pfd;
    gdiobj *dc = gdi_get(hdc, OBJ_DC);
    if (!dc || format != 1) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    HWND hwnd = dc->u.dc.hwnd;
    if (!hwnd) return TRUE;
    gdi_lock();
    int free_slot = -1;
    for (int i = 0; i < MAX_PF_WINDOWS; i++) {
        if (pf_windows[i].hwnd == hwnd) {
            BOOL ok = pf_windows[i].format == format;   /* the format of a window cannot change */
            gdi_unlock();
            return ok;
        }
        if (!pf_windows[i].hwnd && free_slot < 0) free_slot = i;
    }
    if (free_slot >= 0) { pf_windows[free_slot].hwnd = hwnd; pf_windows[free_slot].format = format; }
    gdi_unlock();
    return free_slot >= 0;
}

GDI int GetPixelFormat(HDC hdc)
{
    gdiobj *dc = gdi_get(hdc, OBJ_DC);
    if (!dc) return 0;
    int r = 0;
    gdi_lock();
    for (int i = 0; i < MAX_PF_WINDOWS; i++)
        if (dc->u.dc.hwnd && pf_windows[i].hwnd == dc->u.dc.hwnd) { r = pf_windows[i].format; break; }
    gdi_unlock();
    return r;
}

/* no OpenGL yet (phase 7c-5): nothing can have rendered into the back buffer */
GDI BOOL SwapBuffers(HDC hdc)
{
    (void)hdc;
    SetLastError(ERROR_INVALID_FUNCTION);
    return FALSE;
}
