/* dwrite_basic.c - phase 10: DirectWrite as Skia uses it. The system
 * collection has families; a font matches, gives a face with glyphs,
 * metrics, tables, an outline and a rendered glyph run; system fallback
 * maps text; GDI interop turns a LOGFONT into a font; a font file
 * reference made from a path gives the same face. No font names are
 * printed: they depend on the host. Output must match
 * tests/expected/dwrite_basic.out.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define COBJMACROS
#include "testlib.h"
#include <dwrite_2.h>

TESTLIB_CRT

static const GUID iid_factory = { 0xb859ee5a, 0xd838, 0x4b5b, { 0xa2, 0xe8, 0x1a, 0xdc, 0x7d, 0x93, 0xdb, 0x48 } };
static const GUID iid_factory2 = { 0x0439fc60, 0xca44, 0x4994, { 0x8d, 0xee, 0x3a, 0x9a, 0xf7, 0xb7, 0x32, 0xec } };
static const GUID iid_local_loader = { 0xb2d9f3ec, 0xc9fe, 0x4a11, { 0xa2, 0xec, 0xd8, 0x62, 0x08, 0xf7, 0xc0, 0xa2 } };

/* ---- a geometry sink that counts ---- */
typedef struct { FLOAT x, y; } pt2;
typedef struct { void **lpVtbl; int figures, lines, curves; } sink;
static HRESULT __stdcall sk_qi(void *s, REFIID i, void **o) { (void)s; (void)i; *o = NULL; return E_NOINTERFACE; }
static ULONG __stdcall sk_ref(void *s) { (void)s; return 1; }
static void __stdcall sk_fill(void *s, UINT32 m) { (void)s; (void)m; }
static void __stdcall sk_flags(void *s, UINT32 f) { (void)s; (void)f; }
static void __stdcall sk_begin(sink *s, pt2 p, UINT32 b) { (void)p; (void)b; s->figures++; }
static void __stdcall sk_lines(sink *s, const pt2 *p, UINT32 n) { (void)p; s->lines += (int)n; }
static void __stdcall sk_beziers(sink *s, const pt2 *b, UINT32 n) { (void)b; s->curves += (int)n; }
static void __stdcall sk_end(void *s, UINT32 e) { (void)s; (void)e; }
static HRESULT __stdcall sk_close(void *s) { (void)s; return S_OK; }
static void *sink_vtbl[] = {
    (void *)sk_qi, (void *)sk_ref, (void *)sk_ref, (void *)sk_fill, (void *)sk_flags, (void *)sk_begin,
    (void *)sk_lines, (void *)sk_beziers, (void *)sk_end, (void *)sk_close };

/* ---- a text analysis source over one string ---- */
typedef struct { IDWriteTextAnalysisSourceVtbl *lpVtbl; const WCHAR *text; UINT32 len; } source;
static HRESULT __stdcall src_text(source *s, UINT32 pos, const WCHAR **t, UINT32 *n)
{
    *t = pos < s->len ? s->text + pos : NULL;
    *n = pos < s->len ? s->len - pos : 0;
    return S_OK;
}
static HRESULT __stdcall src_before(source *s, UINT32 pos, const WCHAR **t, UINT32 *n)
{
    *t = pos ? s->text : NULL;
    *n = pos;
    return S_OK;
}
static DWRITE_READING_DIRECTION __stdcall src_dir(void *s) { (void)s; return DWRITE_READING_DIRECTION_LEFT_TO_RIGHT; }
static HRESULT __stdcall src_locale(source *s, UINT32 pos, UINT32 *n, const WCHAR **loc)
{
    *n = s->len - pos;
    *loc = L"en-us";
    return S_OK;
}
static HRESULT __stdcall src_numsub(void *s, UINT32 pos, UINT32 *n, IDWriteNumberSubstitution **ns)
{
    (void)s; (void)pos;
    *n = 0;
    *ns = NULL;
    return S_OK;
}
static IDWriteTextAnalysisSourceVtbl source_vtbl = {
    (void *)sk_qi, (void *)sk_ref, (void *)sk_ref, (void *)src_text, (void *)src_before, (void *)src_dir,
    (void *)src_locale, (void *)src_numsub };

void start(void)
{
    IDWriteFactory *f = NULL;
    HRESULT hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, &iid_factory, (IUnknown **)&f);
    t_check(SUCCEEDED(hr) && f, "DWriteCreateFactory (shared)", (unsigned)hr);
    IDWriteFactory2 *f2 = NULL;
    t_check(SUCCEEDED(IDWriteFactory_QueryInterface(f, &iid_factory2, (void **)&f2)), "QueryInterface IDWriteFactory2", 0);

    IDWriteFontCollection *sys = NULL;
    t_check(SUCCEEDED(IDWriteFactory_GetSystemFontCollection(f, &sys, FALSE)), "system font collection", 0);
    UINT32 nfam = IDWriteFontCollection_GetFontFamilyCount(sys);
    t_check(nfam > 0, "it has families", 0);

    IDWriteFontFamily *fam = NULL;
    IDWriteFontCollection_GetFontFamily(sys, 0, &fam);
    IDWriteLocalizedStrings *names = NULL;
    t_check(fam && SUCCEEDED(IDWriteFontFamily_GetFamilyNames(fam, &names)), "family names", 0);
    WCHAR name[128];
    IDWriteLocalizedStrings_GetString(names, 0, name, 128);
    UINT32 idx = 99;
    BOOL exists = FALSE;
    IDWriteFontCollection_FindFamilyName(sys, name, &idx, &exists);
    t_check(exists && idx == 0, "FindFamilyName finds it again", idx);
    IDWriteFontCollection_FindFamilyName(sys, L"No Such Family Here", &idx, &exists);
    t_check(!exists && idx == 0xFFFFFFFF, "an unknown family is not found", idx);
    IDWriteLocalizedStrings_Release(names);
    IDWriteFontFamily_Release(fam);

    /* a family with a Latin regular face: through GDI interop, as Skia's legacy path does */
    IDWriteGdiInterop *gi = NULL;
    t_check(SUCCEEDED(IDWriteFactory_GetGdiInterop(f, &gi)), "GetGdiInterop", 0);
    LOGFONTW lf;
    memset(&lf, 0, sizeof lf);
    lf.lfWeight = 400;
    lstrcpyW(lf.lfFaceName, L"Arial");
    IDWriteFont *font = NULL;
    t_check(SUCCEEDED(IDWriteGdiInterop_CreateFontFromLOGFONT(gi, &lf, &font)) && font, "CreateFontFromLOGFONT(Arial)", 0);
    LOGFONTW back;
    BOOL is_sys = FALSE;
    t_check(SUCCEEDED(IDWriteGdiInterop_ConvertFontToLOGFONT(gi, font, &back, &is_sys)) && back.lfFaceName[0] && is_sys,
            "ConvertFontToLOGFONT", 0);

    IDWriteFontFamily *ff = NULL;
    t_check(SUCCEEDED(IDWriteFont_GetFontFamily(font, &ff)), "the font's family", 0);
    IDWriteFont *match = NULL;
    t_check(SUCCEEDED(IDWriteFontFamily_GetFirstMatchingFont(ff, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                                             DWRITE_FONT_STYLE_NORMAL, &match)), "GetFirstMatchingFont", 0);
    IDWriteFont *bold = NULL;
    IDWriteFontFamily_GetFirstMatchingFont(ff, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STRETCH_NORMAL, DWRITE_FONT_STYLE_NORMAL, &bold);
    t_check(bold && IDWriteFont_GetWeight(bold) >= 600, "a bold match is bold (real or simulated)", IDWriteFont_GetWeight(bold));
    BOOL has = FALSE;
    t_check(SUCCEEDED(IDWriteFont_HasCharacter(match, 'A', &has)) && has, "HasCharacter('A')", 0);
    IDWriteLocalizedStrings *full = NULL;
    t_check(SUCCEEDED(IDWriteFont_GetInformationalStrings(match, DWRITE_INFORMATIONAL_STRING_FULL_NAME, &full, &exists)) &&
            exists, "informational string: full name", 0);
    if (full) IDWriteLocalizedStrings_Release(full);

    IDWriteFontFace *face = NULL;
    t_check(SUCCEEDED(IDWriteFont_CreateFontFace(match, &face)) && face, "CreateFontFace", 0);
    DWRITE_FONT_METRICS fm;
    IDWriteFontFace_GetMetrics(face, &fm);
    t_check(fm.designUnitsPerEm >= 16 && fm.ascent > 0 && fm.descent > 0, "font metrics", fm.designUnitsPerEm);
    t_check(IDWriteFontFace_GetGlyphCount(face) > 1, "glyph count", 0);
    UINT32 cps[3] = { 'A', 'g', 0x10FFFD };
    UINT16 gl[3];
    IDWriteFontFace_GetGlyphIndices(face, cps, 3, gl);
    t_check(gl[0] && gl[1] && gl[0] != gl[1] && !gl[2], "GetGlyphIndices", gl[2]);
    DWRITE_GLYPH_METRICS gm[2];
    t_check(SUCCEEDED(IDWriteFontFace_GetDesignGlyphMetrics(face, gl, 2, gm, FALSE)) && gm[0].advanceWidth > 0 &&
            gm[0].advanceWidth < fm.designUnitsPerEm * 2u, "GetDesignGlyphMetrics", gm[0].advanceWidth);
    const void *tab;
    UINT32 tsize;
    void *ctx;
    t_check(SUCCEEDED(IDWriteFontFace_TryGetFontTable(face, DWRITE_MAKE_OPENTYPE_TAG('c', 'm', 'a', 'p'), &tab, &tsize,
                                                      &ctx, &exists)) && exists && tsize > 4, "TryGetFontTable(cmap)", 0);
    IDWriteFontFace_ReleaseFontTable(face, ctx);
    IDWriteFontFace_TryGetFontTable(face, DWRITE_MAKE_OPENTYPE_TAG('z', 'z', 'z', 'z'), &tab, &tsize, &ctx, &exists);
    t_check(!exists, "a missing table", 0);

    sink s = { sink_vtbl, 0, 0, 0 };
    t_check(SUCCEEDED(IDWriteFontFace_GetGlyphRunOutline(face, 32.0f, gl, NULL, NULL, 2, FALSE, FALSE,
                                                         (IDWriteGeometrySink *)&s)) &&
            s.figures >= 2 && s.lines + s.curves > 4, "GetGlyphRunOutline", (unsigned)s.figures);

    /* render "Ag" at 20 px */
    FLOAT adv[2] = { 12, 12 };
    DWRITE_GLYPH_RUN run = { face, 20.0f, 2, gl, adv, NULL, FALSE, 0 };
    IDWriteGlyphRunAnalysis *ga = NULL;
    t_check(SUCCEEDED(IDWriteFactory_CreateGlyphRunAnalysis(f, &run, 1.0f, NULL, DWRITE_RENDERING_MODE_NATURAL,
                                                            DWRITE_MEASURING_MODE_NATURAL, 10, 30, &ga)), "CreateGlyphRunAnalysis", 0);
    RECT r, r1;
    IDWriteGlyphRunAnalysis_GetAlphaTextureBounds(ga, DWRITE_TEXTURE_CLEARTYPE_3x1, &r);
    IDWriteGlyphRunAnalysis_GetAlphaTextureBounds(ga, DWRITE_TEXTURE_ALIASED_1x1, &r1);
    t_check(r.right > r.left && r.bottom > r.top && r.top < 30 && r.bottom > 25 && r.left >= 8,
            "ClearType texture bounds around the baseline", (unsigned)r.top);
    t_check(r1.right == r1.left, "no aliased texture in a ClearType run", 0);
    UINT32 tex = (UINT32)((r.right - r.left) * (r.bottom - r.top) * 3);
    BYTE *buf = HeapAlloc(GetProcessHeap(), 0, tex);
    IDWriteGlyphRunAnalysis_CreateAlphaTexture(ga, DWRITE_TEXTURE_CLEARTYPE_3x1, &r, buf, tex);
    UINT32 lit = 0;
    for (UINT32 i = 0; i < tex; i++) lit += buf[i] > 128;
    t_check(lit > 20, "the texture has ink", 0);
    HeapFree(GetProcessHeap(), 0, buf);
    IDWriteGlyphRunAnalysis_Release(ga);

    IDWriteGlyphRunAnalysis *gg = NULL;
    IDWriteFactory2_CreateGlyphRunAnalysis(f2, &run, NULL, DWRITE_RENDERING_MODE_NATURAL, DWRITE_MEASURING_MODE_NATURAL,
                                           DWRITE_GRID_FIT_MODE_DEFAULT, DWRITE_TEXT_ANTIALIAS_MODE_GRAYSCALE, 0, 0, &gg);
    IDWriteGlyphRunAnalysis_GetAlphaTextureBounds(gg, DWRITE_TEXTURE_ALIASED_1x1, &r1);
    t_check(gg && r1.right > r1.left, "grayscale analysis fills the 1x1 texture", 0);
    IDWriteGlyphRunAnalysis_Release(gg);

    /* system fallback */
    IDWriteFontFallback *fb = NULL;
    t_check(SUCCEEDED(IDWriteFactory2_GetSystemFontFallback(f2, &fb)), "GetSystemFontFallback", 0);
    source src = { &source_vtbl, L"Hello", 5 };
    UINT32 mlen = 0;
    IDWriteFont *mf = NULL;
    FLOAT scale = 0;
    t_check(SUCCEEDED(IDWriteFontFallback_MapCharacters(fb, (IDWriteTextAnalysisSource *)&src, 0, 5, NULL, NULL,
                                                        DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                                        DWRITE_FONT_STRETCH_NORMAL, &mlen, &mf, &scale)) &&
            mf && mlen == 5 && scale == 1.0f, "MapCharacters maps Latin text in one run", mlen);
    if (mf) IDWriteFont_Release(mf);

    /* the same face from a file reference */
    IDWriteFontFile *file = NULL;
    UINT32 nf = 1;
    IDWriteFontFace_GetFiles(face, &nf, &file);
    const void *key;
    UINT32 ksize;
    IDWriteFontFile_GetReferenceKey(file, &key, &ksize);
    IDWriteFontFileLoader *ld = NULL;
    IDWriteFontFile_GetLoader(file, &ld);
    IDWriteLocalFontFileLoader *ll = NULL;
    t_check(SUCCEEDED(IDWriteFontFileLoader_QueryInterface(ld, &iid_local_loader, (void **)&ll)), "a local file loader", 0);
    WCHAR path[300];
    t_check(SUCCEEDED(IDWriteLocalFontFileLoader_GetFilePathFromKey(ll, key, ksize, path, 300)) && path[1] == ':',
            "GetFilePathFromKey gives a DOS path", path[1]);
    IDWriteFontFile *file2 = NULL;
    t_check(SUCCEEDED(IDWriteFactory_CreateFontFileReference(f, path, NULL, &file2)), "CreateFontFileReference", 0);
    BOOL supported = FALSE;
    DWRITE_FONT_FILE_TYPE ftype;
    DWRITE_FONT_FACE_TYPE fctype;
    UINT32 nfaces = 0;
    IDWriteFontFile_Analyze(file2, &supported, &ftype, &fctype, &nfaces);
    t_check(supported && nfaces >= 1, "Analyze: a supported font file", nfaces);
    IDWriteFontFace *face2 = NULL;
    t_check(SUCCEEDED(IDWriteFactory_CreateFontFace(f, fctype, 1, &file2, IDWriteFontFace_GetIndex(face),
                                                    DWRITE_FONT_SIMULATIONS_NONE, &face2)), "CreateFontFace from the file", 0);
    UINT16 gl2[2];
    IDWriteFontFace_GetGlyphIndices(face2, cps, 2, gl2);
    t_check(gl2[0] == gl[0] && gl2[1] == gl[1], "same glyphs", 0);
    IDWriteFont *again = NULL;
    t_check(SUCCEEDED(IDWriteFontCollection_GetFontFromFontFace(sys, face2, &again)) && again,
            "GetFontFromFontFace finds it in the system collection", 0);
    t_check(IDWriteFactory_CreateFontFileReference(f, L"C:\\no\\such\\font.ttf", NULL, &file) != S_OK,
            "a missing file is refused", 0);

    t_out(t_failures ? "dwrite_basic: FAILED\n" : "dwrite_basic: all passed\n");
    ExitProcess(t_failures != 0);
}
