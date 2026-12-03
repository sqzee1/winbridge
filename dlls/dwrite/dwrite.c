/* dwrite.c - DirectWrite (phase 10): what Skia and Chromium use.
 *
 *   IDWriteFactory, 1, 2      system collection, custom collections and
 *                             file loaders, font faces, rendering params,
 *                             glyph run analysis, system font fallback,
 *                             GDI interop (LOGFONT <-> font)
 *   IDWriteFontCollection     families of fonts; the system one comes from
 *                             fontconfig through the host (wb/dwriteinfo.h)
 *   IDWriteFontFace           FreeType on the host, over the file bytes
 *                             this DLL maps (or a loader's stream gives)
 *
 * Text layout, text formats and the text analyzer are not here: Chromium
 * shapes with HarfBuzz and draws with Skia. Unsupported methods return
 * E_NOTIMPL.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "wb/minidll.h"
#include "wb/dwriteinfo.h"

typedef float FLOAT;
typedef uint32_t UINT32;
typedef uint16_t UINT16;
typedef int32_t INT32;
typedef uint64_t UINT64;
typedef struct { DWORD dwLowDateTime, dwHighDateTime; } FILETIME;
typedef struct { FLOAT x, y; } D2D1_POINT_2F;
typedef struct { D2D1_POINT_2F p1, p2, p3; } D2D1_BEZIER_SEGMENT;
typedef struct { FLOAT m11, m12, m21, m22, dx, dy; } DWRITE_MATRIX;
typedef struct { FLOAT advanceOffset, ascenderOffset; } DWRITE_GLYPH_OFFSET;
typedef struct {
    UINT16 designUnitsPerEm, ascent, descent;
    int16_t lineGap;
    UINT16 capHeight, xHeight;
    int16_t underlinePosition;
    UINT16 underlineThickness;
    int16_t strikethroughPosition;
    UINT16 strikethroughThickness;
} DWRITE_FONT_METRICS;

IMPORT HANDLE CreateFileW(LPCWSTR, DWORD, DWORD, void *, DWORD, DWORD, HANDLE);
IMPORT HANDLE CreateFileMappingW(HANDLE, void *, DWORD, DWORD, DWORD, LPCWSTR);
IMPORT void  *MapViewOfFile(HANDLE, DWORD, DWORD, DWORD, SIZE_T);
IMPORT BOOL   UnmapViewOfFile(const void *);
IMPORT BOOL   GetFileSizeEx(HANDLE, LARGE_INTEGER *);
IMPORT BOOL   GetFileTime(HANDLE, FILETIME *, FILETIME *, FILETIME *);
IMPORT BOOL   CloseHandle(HANDLE);
IMPORT void   InitializeSRWLock(void *);
IMPORT void   AcquireSRWLockExclusive(void *);
IMPORT void   ReleaseSRWLockExclusive(void *);

#define INVALID_HANDLE ((HANDLE)(LONG_PTR)-1)
#define E_NOT_SUFFICIENT_BUFFER_ ((HRESULT)0x8007007A)
#define DWRITE_E_FILEFORMAT   ((HRESULT)0x88985000)
#define DWRITE_E_NOFONT       ((HRESULT)0x88985002)
#define DWRITE_E_FILENOTFOUND ((HRESULT)0x88985003)
#define FAILED(hr)    ((HRESULT)(hr) < 0)
#define SUCCEEDED(hr) ((HRESULT)(hr) >= 0)

static UINT32 wlen(const WCHAR *s) { UINT32 n = 0; while (s[n]) n++; return n; }
static WCHAR wup(WCHAR c) { return c >= 'a' && c <= 'z' ? (WCHAR)(c - 32) : c; }
static int wieq(const WCHAR *a, const WCHAR *b)
{
    while (*a && wup(*a) == wup(*b)) { a++; b++; }
    return wup(*a) == wup(*b);
}
static void utf8_to_w(const char *s, WCHAR *out, int cap)
{
    int n = MultiByteToWideChar(65001, 0, s, -1, out, cap);
    if (n <= 0) out[0] = 0; else out[cap - 1] = 0;
}

static int unix_call(UINT32 func, void *p) { return NT_SUCCESS(NtWbUnixCall(WB_UNIX_DWRITE, func, p)) ? 0 : -1; }

/* ---------------- COM plumbing ---------------- */

#define GUIDDEF(name, a, b, c, d0, d1, d2, d3, d4, d5, d6, d7) \
    static const GUID name = { a, b, c, { d0, d1, d2, d3, d4, d5, d6, d7 } }
GUIDDEF(IID_IUnknown_,             0x00000000, 0x0000, 0x0000, 0xc0, 0, 0, 0, 0, 0, 0, 0x46);
GUIDDEF(IID_IDWriteFactory,        0xb859ee5a, 0xd838, 0x4b5b, 0xa2, 0xe8, 0x1a, 0xdc, 0x7d, 0x93, 0xdb, 0x48);
GUIDDEF(IID_IDWriteFactory1,       0x30572f99, 0xdac6, 0x41db, 0xa1, 0x6e, 0x04, 0x86, 0x30, 0x7e, 0x60, 0x6a);
GUIDDEF(IID_IDWriteFactory2,       0x0439fc60, 0xca44, 0x4994, 0x8d, 0xee, 0x3a, 0x9a, 0xf7, 0xb7, 0x32, 0xec);
GUIDDEF(IID_IDWriteFontFileLoader, 0x727cad4e, 0xd6af, 0x4c9e, 0x8a, 0x08, 0xd6, 0x95, 0xb1, 0x1c, 0xaa, 0x49);
GUIDDEF(IID_IDWriteLocalFontFileLoader, 0xb2d9f3ec, 0xc9fe, 0x4a11, 0xa2, 0xec, 0xd8, 0x62, 0x08, 0xf7, 0xc0, 0xa2);
GUIDDEF(IID_IDWriteFontFileStream, 0x6d4865fe, 0x0ab8, 0x4d91, 0x8f, 0x62, 0x5d, 0xd6, 0xbe, 0x34, 0xa3, 0xe0);
GUIDDEF(IID_IDWriteFontFile,       0x739d886a, 0xcef5, 0x47dc, 0x87, 0x69, 0x1a, 0x8b, 0x41, 0xbe, 0xbb, 0xb0);
GUIDDEF(IID_IDWriteRenderingParams, 0x2f0da53a, 0x2add, 0x47cd, 0x82, 0xee, 0xd9, 0xec, 0x34, 0x68, 0x8e, 0x75);
GUIDDEF(IID_IDWriteFontFace,       0x5f49804d, 0x7024, 0x4d43, 0xbf, 0xa9, 0xd2, 0x59, 0x84, 0xf5, 0x38, 0x49);
GUIDDEF(IID_IDWriteFontCollection, 0xa84cee02, 0x3eea, 0x4eee, 0xa8, 0x27, 0x87, 0xc1, 0xa0, 0x2a, 0x0f, 0xcc);
GUIDDEF(IID_IDWriteFontList,       0x1a0d8438, 0x1d97, 0x4ec1, 0xae, 0xf9, 0xa2, 0xfb, 0x86, 0xed, 0x6a, 0xcb);
GUIDDEF(IID_IDWriteFontFamily,     0xda20d8ef, 0x812a, 0x4c43, 0x98, 0x02, 0x62, 0xec, 0x4a, 0xbd, 0x7a, 0xdd);
GUIDDEF(IID_IDWriteFont,           0xacd16696, 0x8c14, 0x4f5d, 0x87, 0x7e, 0xfe, 0x3f, 0xc1, 0xd3, 0x27, 0x37);
GUIDDEF(IID_IDWriteLocalizedStrings, 0x08256209, 0x099a, 0x4b34, 0xb8, 0x6d, 0xc2, 0x2b, 0x11, 0x0e, 0x77, 0x71);
GUIDDEF(IID_IDWriteGlyphRunAnalysis, 0x7d97dbf7, 0xe085, 0x42d4, 0x81, 0xe3, 0x6a, 0x88, 0x3b, 0xde, 0xd1, 0x18);
GUIDDEF(IID_IDWriteFontFallback,   0xefa008f9, 0xf7a1, 0x48bf, 0xb0, 0x5c, 0xf2, 0x24, 0x71, 0x3c, 0xc0, 0xff);
GUIDDEF(IID_IDWriteGdiInterop,     0x1edd9491, 0x9853, 0x4299, 0x89, 0x8f, 0x64, 0x32, 0x98, 0x3b, 0x6f, 0x3a);

typedef struct { void **vtbl; } COMOBJ;
#define VCALL(obj, idx, type, ...) ((type)(((COMOBJ *)(obj))->vtbl[idx]))((obj), ##__VA_ARGS__)
static ULONG com_addref(void *o)  { return VCALL(o, 1, ULONG (*)(void *)); }
static ULONG com_release(void *o) { return VCALL(o, 2, ULONG (*)(void *)); }

/* every object here: vtable, refcount, destructor */
typedef struct obj {
    void       **vtbl;
    LONG         ref;
    void       (*destroy)(struct obj *);
    const GUID  *iids[4];
} obj;

static HRESULT obj_qi(obj *o, REFIID iid, void **out)
{
    if (!out) return E_POINTER;
    *out = NULL;
    if (guid_eq(iid, &IID_IUnknown_)) goto ok;
    for (int i = 0; i < 4 && o->iids[i]; i++) if (guid_eq(iid, o->iids[i])) goto ok;
    return E_NOINTERFACE;
ok:
    __atomic_add_fetch(&o->ref, 1, __ATOMIC_ACQ_REL);
    *out = o;
    return S_OK;
}
static ULONG obj_addref(obj *o) { return (ULONG)__atomic_add_fetch(&o->ref, 1, __ATOMIC_ACQ_REL); }
static ULONG obj_release(obj *o)
{
    LONG r = __atomic_sub_fetch(&o->ref, 1, __ATOMIC_ACQ_REL);
    if (!r) { if (o->destroy) o->destroy(o); heap_free(o); }
    return (ULONG)r;
}
static void *obj_new(SIZE_T size, void **vtbl, void (*destroy)(obj *), const GUID *i0, const GUID *i1, const GUID *i2)
{
    obj *o = heap_zalloc(size);
    if (!o) return NULL;
    o->vtbl = vtbl;
    o->ref = 1;
    o->destroy = destroy;
    o->iids[0] = i0;
    o->iids[1] = i1;
    o->iids[2] = i2;
    return o;
}

static HRESULT __stdcall m_qi(obj *o, REFIID iid, void **out) { return obj_qi(o, iid, out); }
static ULONG   __stdcall m_addref(obj *o) { return obj_addref(o); }
static ULONG   __stdcall m_release(obj *o) { return obj_release(o); }
static HRESULT __stdcall m_notimpl(void) { return E_NOTIMPL; }
#define IUNK (void *)m_qi, (void *)m_addref, (void *)m_release
#define NI   (void *)m_notimpl

/* ======================================================================
 * Localized strings: one en-us string each
 * ====================================================================== */

typedef struct { obj o; UINT32 n; WCHAR s[2][128]; WCHAR loc[2][16]; } lstrings;

static UINT32 __stdcall ls_GetCount(lstrings *t) { return t->n; }
static HRESULT __stdcall ls_FindLocaleName(lstrings *t, const WCHAR *name, UINT32 *idx, BOOL *exists)
{
    for (UINT32 i = 0; i < t->n; i++) if (wieq(t->loc[i], name)) { *idx = i; *exists = TRUE; return S_OK; }
    *idx = 0xFFFFFFFF;
    *exists = FALSE;
    return S_OK;
}
static HRESULT copy_out(const WCHAR *s, WCHAR *buf, UINT32 size)
{
    UINT32 n = wlen(s);
    if (size <= n) { if (size) buf[0] = 0; return E_NOT_SUFFICIENT_BUFFER_; }
    memcpy(buf, s, (n + 1) * 2);
    return S_OK;
}
static HRESULT __stdcall ls_GetLocaleNameLength(lstrings *t, UINT32 i, UINT32 *len)
{
    if (i >= t->n) return E_INVALIDARG;
    *len = wlen(t->loc[i]);
    return S_OK;
}
static HRESULT __stdcall ls_GetLocaleName(lstrings *t, UINT32 i, WCHAR *buf, UINT32 size)
{
    return i >= t->n ? E_INVALIDARG : copy_out(t->loc[i], buf, size);
}
static HRESULT __stdcall ls_GetStringLength(lstrings *t, UINT32 i, UINT32 *len)
{
    if (i >= t->n) return E_INVALIDARG;
    *len = wlen(t->s[i]);
    return S_OK;
}
static HRESULT __stdcall ls_GetString(lstrings *t, UINT32 i, WCHAR *buf, UINT32 size)
{
    return i >= t->n ? E_INVALIDARG : copy_out(t->s[i], buf, size);
}
static void *ls_vtbl[] = { IUNK, ls_GetCount, ls_FindLocaleName, ls_GetLocaleNameLength, ls_GetLocaleName,
                           ls_GetStringLength, ls_GetString };

static lstrings *lstrings_new(const WCHAR *s)
{
    lstrings *t = obj_new(sizeof *t, ls_vtbl, NULL, &IID_IDWriteLocalizedStrings, NULL, NULL);
    if (!t) return NULL;
    static const WCHAR en[] = { 'e','n','-','u','s',0 };
    t->n = 1;
    UINT32 n = wlen(s);
    if (n > 127) n = 127;
    memcpy(t->s[0], s, n * 2);
    memcpy(t->loc[0], en, sizeof en);
    return t;
}

/* ======================================================================
 * Font files. Our local loader's key is the Windows path; its stream maps
 * the whole file. A file from another loader is read through that
 * loader's stream, as one fragment covering the whole file.
 * ====================================================================== */

typedef struct { obj o; HANDLE file, map; const uint8_t *view; UINT64 size; UINT64 mtime; } fstream;

static void fstream_destroy(obj *o)
{
    fstream *s = (fstream *)o;
    if (s->view) UnmapViewOfFile(s->view);
    if (s->map) CloseHandle(s->map);
    if (s->file && s->file != INVALID_HANDLE) CloseHandle(s->file);
}
static HRESULT __stdcall fs_ReadFileFragment(fstream *s, const void **start, UINT64 off, UINT64 size, void **ctx)
{
    *ctx = NULL;
    if (off > s->size || size > s->size - off) { *start = NULL; return E_FAIL; }
    *start = s->view + off;
    return S_OK;
}
static void __stdcall fs_ReleaseFileFragment(fstream *s, void *ctx) { (void)s; (void)ctx; }
static HRESULT __stdcall fs_GetFileSize(fstream *s, UINT64 *size) { *size = s->size; return S_OK; }
static HRESULT __stdcall fs_GetLastWriteTime(fstream *s, UINT64 *t) { *t = s->mtime; return S_OK; }
static void *fs_vtbl[] = { IUNK, fs_ReadFileFragment, fs_ReleaseFileFragment, fs_GetFileSize, fs_GetLastWriteTime };

static HRESULT stream_open(const WCHAR *path, fstream **out)
{
    fstream *s = obj_new(sizeof *s, fs_vtbl, fstream_destroy, &IID_IDWriteFontFileStream, NULL, NULL);
    if (!s) return E_OUTOFMEMORY;
    s->file = CreateFileW(path, 0x80000000, 1, NULL, 3, 0, NULL);
    LARGE_INTEGER sz;
    FILETIME ft;
    if (s->file == INVALID_HANDLE || !GetFileSizeEx(s->file, &sz) || !sz.QuadPart) goto fail;
    s->size = (UINT64)sz.QuadPart;
    if (GetFileTime(s->file, NULL, NULL, &ft)) s->mtime = ((UINT64)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    s->map = CreateFileMappingW(s->file, NULL, 2 /* PAGE_READONLY */, 0, 0, NULL);
    if (!s->map) goto fail;
    s->view = MapViewOfFile(s->map, 4 /* FILE_MAP_READ */, 0, 0, 0);
    if (!s->view) goto fail;
    *out = s;
    return S_OK;
fail:
    obj_release(&s->o);
    return DWRITE_E_FILENOTFOUND;
}

/* the local loader: a static singleton */
static HRESULT __stdcall ll_CreateStreamFromKey(void *self, const void *key, UINT32 size, void **out)
{
    (void)self;
    if (!key || size < 2) return E_INVALIDARG;
    return stream_open(key, (fstream **)out);
}
static HRESULT __stdcall ll_GetFilePathLengthFromKey(void *self, const void *key, UINT32 size, UINT32 *len)
{
    (void)self; (void)size;
    *len = wlen(key);
    return S_OK;
}
static HRESULT __stdcall ll_GetFilePathFromKey(void *self, const void *key, UINT32 size, WCHAR *path, UINT32 cap)
{
    (void)self; (void)size;
    return copy_out(key, path, cap);
}
static HRESULT __stdcall ll_GetLastWriteTimeFromKey(void *self, const void *key, UINT32 size, FILETIME *t)
{
    fstream *s;
    HRESULT hr = ll_CreateStreamFromKey(self, key, size, (void **)&s);
    if (FAILED(hr)) return hr;
    t->dwLowDateTime = (DWORD)s->mtime;
    t->dwHighDateTime = (DWORD)(s->mtime >> 32);
    obj_release(&s->o);
    return S_OK;
}
static HRESULT __stdcall ll_qi(obj *o, REFIID iid, void **out) { return obj_qi(o, iid, out); }
static ULONG __stdcall ll_addref(obj *o) { (void)o; return 2; }
static ULONG __stdcall ll_release(obj *o) { (void)o; return 1; }
static void *ll_vtbl[] = { ll_qi, ll_addref, ll_release, ll_CreateStreamFromKey, ll_GetFilePathLengthFromKey,
                           ll_GetFilePathFromKey, ll_GetLastWriteTimeFromKey };
static obj local_loader = { ll_vtbl, 1, NULL, { &IID_IDWriteFontFileLoader, &IID_IDWriteLocalFontFileLoader, 0, 0 } };

/* IDWriteFontFile: key + loader; the bytes are fetched once, on demand */
typedef struct {
    obj         o;
    void       *loader;
    uint8_t    *key;
    UINT32      key_size;
    void       *stream;         /* IDWriteFontFileStream, once read */
    const void *data;
    UINT64      size;
    void       *frag;
    void       *lock;           /* SRWLOCK */
} ffile;

static void ffile_destroy(obj *o)
{
    ffile *f = (ffile *)o;
    if (f->stream) {
        VCALL(f->stream, 4, void (*)(void *, void *), f->frag);     /* ReleaseFileFragment */
        com_release(f->stream);
    }
    if (f->loader) com_release(f->loader);
    heap_free(f->key);
}
static HRESULT __stdcall ff_GetReferenceKey(ffile *f, const void **key, UINT32 *size)
{
    *key = f->key;
    *size = f->key_size;
    return S_OK;
}
static HRESULT __stdcall ff_GetLoader(ffile *f, void **loader)
{
    com_addref(f->loader);
    *loader = f->loader;
    return S_OK;
}

/* the whole file in memory, for FreeType */
static HRESULT ffile_data(ffile *f)
{
    AcquireSRWLockExclusive(&f->lock);
    HRESULT hr = S_OK;
    if (!f->data) {
        void *st = NULL;
        hr = VCALL(f->loader, 3, HRESULT (*)(void *, const void *, UINT32, void **), f->key, f->key_size, &st);
        UINT64 size = 0;
        if (SUCCEEDED(hr)) hr = VCALL(st, 5, HRESULT (*)(void *, UINT64 *), &size);   /* GetFileSize */
        const void *p = NULL;
        void *frag = NULL;
        if (SUCCEEDED(hr))
            hr = VCALL(st, 3, HRESULT (*)(void *, const void **, UINT64, UINT64, void **), &p, 0, size, &frag);
        if (SUCCEEDED(hr)) { f->stream = st; f->data = p; f->size = size; f->frag = frag; }
        else if (st) com_release(st);
    }
    ReleaseSRWLockExclusive(&f->lock);
    return hr;
}

static uint32_t be32(const uint8_t *d) { return (uint32_t)d[0] << 24 | (uint32_t)d[1] << 16 | (uint32_t)d[2] << 8 | d[3]; }
static uint16_t be16(const uint8_t *d) { return (uint16_t)(d[0] << 8 | d[1]); }

/* sfnt: one face; a collection ('ttcf'): its count */
static HRESULT __stdcall ff_Analyze(ffile *f, BOOL *supported, UINT32 *file_type, UINT32 *face_type, UINT32 *faces)
{
    *supported = FALSE;
    *file_type = 0;
    if (face_type) *face_type = 6;                       /* DWRITE_FONT_FACE_TYPE_UNKNOWN */
    *faces = 0;
    if (FAILED(ffile_data(f)) || f->size < 12) return S_OK;
    const uint8_t *d = f->data;
    uint32_t tag = be32(d);
    if (tag == 0x74746366) {                             /* ttcf */
        *supported = TRUE;
        *file_type = 4;                                  /* TRUETYPE_COLLECTION */
        if (face_type) *face_type = 2;
        *faces = be32(d + 8);
    } else if (tag == 0x00010000 || tag == 0x74727565) { /* 1.0, 'true' */
        *supported = TRUE;
        *file_type = 3;                                  /* TRUETYPE */
        if (face_type) *face_type = 1;
        *faces = 1;
    } else if (tag == 0x4F54544F) {                      /* OTTO */
        *supported = TRUE;
        *file_type = 1;                                  /* CFF */
        if (face_type) *face_type = 0;
        *faces = 1;
    }
    return S_OK;
}
static void *ff_vtbl[] = { IUNK, ff_GetReferenceKey, ff_GetLoader, ff_Analyze };

static HRESULT ffile_new(const void *key, UINT32 size, void *loader, ffile **out)
{
    ffile *f = obj_new(sizeof *f, ff_vtbl, ffile_destroy, &IID_IDWriteFontFile, NULL, NULL);
    if (!f) return E_OUTOFMEMORY;
    f->key = heap_alloc(size ? size : 1);
    if (!f->key) { obj_release(&f->o); return E_OUTOFMEMORY; }
    memcpy(f->key, key, size);
    f->key_size = size;
    f->loader = loader;
    com_addref(loader);
    InitializeSRWLock(&f->lock);
    *out = f;
    return S_OK;
}

static HRESULT ffile_from_path(const WCHAR *path, ffile **out)
{
    return ffile_new(path, (wlen(path) + 1) * 2, &local_loader, out);
}

/* unix path from fontconfig -> Z:\path */
static void unix_to_dos(const char *u, WCHAR *out, int cap)
{
    WCHAR tmp[300];
    utf8_to_w(u, tmp, 300);
    int n = 0;
    out[n++] = 'Z';
    out[n++] = ':';
    for (int i = 0; tmp[i] && n < cap - 1; i++) out[n++] = tmp[i] == '/' ? '\\' : tmp[i];
    out[n] = 0;
}

/* ======================================================================
 * Font faces
 * ====================================================================== */

typedef struct {
    obj        o;
    ffile     *file;
    UINT32     index, sims;
    wb_dw_face info;
} fface;

static void fface_destroy(obj *o)
{
    fface *f = (fface *)o;
    if (f->info.handle) unix_call(WB_DW_FACE_CLOSE, &f->info);
    if (f->file) obj_release(&f->file->o);
}

static UINT32 __stdcall fc_GetType(fface *f) { return f->info.is_cff ? 0 : 1; }
static HRESULT __stdcall fc_GetFiles(fface *f, UINT32 *n, void **files)
{
    if (files && *n >= 1) { obj_addref(&f->file->o); files[0] = f->file; }
    *n = 1;
    return S_OK;
}
static UINT32 __stdcall fc_GetIndex(fface *f) { return f->index; }
static UINT32 __stdcall fc_GetSimulations(fface *f) { return f->sims; }
static BOOL __stdcall fc_IsSymbolFont(fface *f) { (void)f; return FALSE; }

static void metrics_of(const wb_dw_face *i, DWRITE_FONT_METRICS *m)
{
    m->designUnitsPerEm = i->units_per_em;
    m->ascent = (UINT16)i->ascent;
    m->descent = (UINT16)i->descent;
    m->lineGap = i->line_gap;
    m->capHeight = (UINT16)i->cap_height;
    m->xHeight = (UINT16)i->x_height;
    m->underlinePosition = i->underline_pos;
    m->underlineThickness = (UINT16)i->underline_thick;
    m->strikethroughPosition = i->strike_pos;
    m->strikethroughThickness = (UINT16)i->strike_thick;
}
static void __stdcall fc_GetMetrics(fface *f, DWRITE_FONT_METRICS *m) { metrics_of(&f->info, m); }
static UINT16 __stdcall fc_GetGlyphCount(fface *f) { return f->info.glyph_count; }

static HRESULT __stdcall fc_GetDesignGlyphMetrics(fface *f, const UINT16 *glyphs, UINT32 n, wb_dw_glyph_metrics *out,
                                                  BOOL sideways)
{
    (void)sideways;
    wb_dw_gmetrics p = { f->info.handle, glyphs, n, out };
    return unix_call(WB_DW_GLYPH_METRICS, &p) ? E_FAIL : S_OK;
}

static HRESULT __stdcall fc_GetGlyphIndices(fface *f, const UINT32 *cps, UINT32 n, UINT16 *glyphs)
{
    wb_dw_indices p = { f->info.handle, cps, n, glyphs };
    if (unix_call(WB_DW_GLYPH_INDICES, &p)) { memset(glyphs, 0, n * 2); return E_FAIL; }
    return S_OK;
}

/* sfnt table directory; the bytes stay in the mapped file */
static HRESULT __stdcall fc_TryGetFontTable(fface *f, UINT32 tag, const void **data, UINT32 *size, void **ctx, BOOL *exists)
{
    *data = NULL;
    *size = 0;
    *ctx = NULL;
    *exists = FALSE;
    const uint8_t *d = f->file->data;
    UINT64 total = f->file->size;
    if (!d || total < 12) return S_OK;
    UINT64 off = 0;
    if (be32(d) == 0x74746366) {
        if (f->index >= be32(d + 8) || 12 + 4ull * (f->index + 1) > total) return S_OK;
        off = be32(d + 12 + 4 * f->index);
    }
    if (off + 12 > total) return S_OK;
    UINT32 n = be16(d + off + 4);
    UINT32 want = ((tag & 0xFF) << 24) | ((tag & 0xFF00) << 8) | ((tag >> 8) & 0xFF00) | (tag >> 24);   /* DWRITE_MAKE_OPENTYPE_TAG is little endian */
    for (UINT32 i = 0; i < n && off + 12 + 16ull * (i + 1) <= total; i++) {
        const uint8_t *r = d + off + 12 + 16 * i;
        if (be32(r) != want) continue;
        UINT32 o = be32(r + 8), l = be32(r + 12);
        if ((UINT64)o + l > total) return S_OK;
        *data = d + o;
        *size = l;
        *exists = TRUE;
        return S_OK;
    }
    return S_OK;
}
static void __stdcall fc_ReleaseFontTable(fface *f, void *ctx) { (void)f; (void)ctx; }

/* outlines into an ID2D1SimplifiedGeometrySink, y down, em units scaled */
#define SINK_SetFillMode 3
#define SINK_BeginFigure 5
#define SINK_AddLines    6
#define SINK_AddBeziers  7
#define SINK_EndFigure   8

static HRESULT __stdcall fc_GetGlyphRunOutline(fface *f, FLOAT em, const UINT16 *glyphs, const FLOAT *adv,
                                               const DWRITE_GLYPH_OFFSET *offs, UINT32 n, BOOL sideways, BOOL rtl,
                                               void *sink)
{
    (void)sideways;
    if (!sink) return E_INVALIDARG;
    VCALL(sink, SINK_SetFillMode, void (*)(void *, UINT32), 1);   /* D2D1_FILL_MODE_WINDING */
    FLOAT scale = em / (FLOAT)f->info.units_per_em, pen = 0;
    wb_dw_cmd *cmds = NULL;
    UINT32 cap = 0;
    for (UINT32 g = 0; g < n; g++) {
        FLOAT a = adv ? adv[g] : 0;
        if (!adv) {
            wb_dw_glyph_metrics gm;
            wb_dw_gmetrics p = { f->info.handle, &glyphs[g], 1, &gm };
            if (!unix_call(WB_DW_GLYPH_METRICS, &p)) a = (FLOAT)gm.advance_width * scale;
        }
        FLOAT ox = (rtl ? pen - a : pen) + (offs ? (rtl ? -offs[g].advanceOffset : offs[g].advanceOffset) : 0);
        FLOAT oy = offs ? -offs[g].ascenderOffset : 0;
        wb_dw_outline o = { f->info.handle, glyphs[g], NULL, 0, 0 };
        unix_call(WB_DW_GLYPH_OUTLINE, &o);
        if (o.count > cap) {
            heap_free(cmds);
            cap = o.count + 64;
            cmds = heap_alloc(cap * sizeof *cmds);
            if (!cmds) return E_OUTOFMEMORY;
        }
        o.cmds = cmds;
        o.cap = cap;
        if (o.count) unix_call(WB_DW_GLYPH_OUTLINE, &o);
        D2D1_POINT_2F cur = { 0, 0 };
        int open = 0;
        for (UINT32 i = 0; i < o.count && i < cap; i++) {
            wb_dw_cmd *c = &cmds[i];
            D2D1_POINT_2F p[3];
            for (int k = 0; k < 3; k++) { p[k].x = ox + c->pt[k * 2] * scale; p[k].y = oy - c->pt[k * 2 + 1] * scale; }
            switch (c->op) {
            case WB_DW_MOVE:
                if (open) VCALL(sink, SINK_EndFigure, void (*)(void *, UINT32), 1);
                VCALL(sink, SINK_BeginFigure, void (*)(void *, D2D1_POINT_2F, UINT32), p[0], 0);   /* FILLED */
                open = 1;
                cur = p[0];
                break;
            case WB_DW_LINE:
                VCALL(sink, SINK_AddLines, void (*)(void *, const D2D1_POINT_2F *, UINT32), &p[0], 1);
                cur = p[0];
                break;
            case WB_DW_QUAD: {          /* quadratic -> cubic */
                D2D1_BEZIER_SEGMENT b;
                b.p1.x = cur.x + 2.0f / 3.0f * (p[0].x - cur.x);
                b.p1.y = cur.y + 2.0f / 3.0f * (p[0].y - cur.y);
                b.p2.x = p[1].x + 2.0f / 3.0f * (p[0].x - p[1].x);
                b.p2.y = p[1].y + 2.0f / 3.0f * (p[0].y - p[1].y);
                b.p3 = p[1];
                VCALL(sink, SINK_AddBeziers, void (*)(void *, const D2D1_BEZIER_SEGMENT *, UINT32), &b, 1);
                cur = p[1];
                break;
            }
            case WB_DW_CUBIC: {
                D2D1_BEZIER_SEGMENT b = { p[0], p[1], p[2] };
                VCALL(sink, SINK_AddBeziers, void (*)(void *, const D2D1_BEZIER_SEGMENT *, UINT32), &b, 1);
                cur = p[2];
                break;
            }
            case WB_DW_CLOSE:
                if (open) VCALL(sink, SINK_EndFigure, void (*)(void *, UINT32), 1);   /* CLOSED */
                open = 0;
                break;
            }
        }
        if (open) VCALL(sink, SINK_EndFigure, void (*)(void *, UINT32), 1);
        pen += rtl ? -a : a;
    }
    heap_free(cmds);
    return S_OK;
}

/* DWRITE_RENDERING_MODE: NATURAL_SYMMETRIC, OUTLINE when big */
static HRESULT __stdcall fc_GetRecommendedRenderingMode(fface *f, FLOAT em, FLOAT ppd, UINT32 measuring, void *params,
                                                        UINT32 *mode)
{
    (void)f; (void)measuring; (void)params;
    *mode = em * ppd > 100.0f ? 6 : 5;
    return S_OK;
}
static HRESULT __stdcall fc_GetGdiCompatibleMetrics(fface *f, FLOAT em, FLOAT ppd, const DWRITE_MATRIX *m,
                                                    DWRITE_FONT_METRICS *out)
{
    (void)em; (void)ppd; (void)m;
    metrics_of(&f->info, out);
    return S_OK;
}
static HRESULT __stdcall fc_GetGdiCompatibleGlyphMetrics(fface *f, FLOAT em, FLOAT ppd, const DWRITE_MATRIX *m,
                                                         BOOL natural, const UINT16 *glyphs, UINT32 n,
                                                         wb_dw_glyph_metrics *out, BOOL sideways)
{
    (void)em; (void)ppd; (void)m; (void)natural;
    return fc_GetDesignGlyphMetrics(f, glyphs, n, out, sideways);
}
static void *fc_vtbl[] = { IUNK, fc_GetType, fc_GetFiles, fc_GetIndex, fc_GetSimulations, fc_IsSymbolFont,
                           fc_GetMetrics, fc_GetGlyphCount, fc_GetDesignGlyphMetrics, fc_GetGlyphIndices,
                           fc_TryGetFontTable, fc_ReleaseFontTable, fc_GetGlyphRunOutline,
                           fc_GetRecommendedRenderingMode, fc_GetGdiCompatibleMetrics,
                           fc_GetGdiCompatibleGlyphMetrics };

static HRESULT fface_new(ffile *file, UINT32 index, UINT32 sims, fface **out)
{
    HRESULT hr = ffile_data(file);
    if (FAILED(hr)) return hr;
    fface *f = obj_new(sizeof *f, fc_vtbl, fface_destroy, &IID_IDWriteFontFace, NULL, NULL);
    if (!f) return E_OUTOFMEMORY;
    f->info.data = file->data;
    f->info.size = file->size;
    f->info.index = index;
    if (unix_call(WB_DW_FACE_OPEN, &f->info)) { f->info.handle = 0; obj_release(&f->o); return DWRITE_E_FILEFORMAT; }
    obj_addref(&file->o);
    f->file = file;
    f->index = index;
    f->sims = sims;
    *out = f;
    return S_OK;
}

/* ======================================================================
 * Collections, families, fonts
 * ====================================================================== */

typedef struct {
    ffile  *file;               /* lazily for the system collection */
    WCHAR   path[300];
    UINT32  index;
    UINT32  weight, style, stretch;
    WCHAR   family[64], face_name[64], ps[64];
    fface  *face;               /* cached, simulations 0 */
} font_rec;

typedef struct { WCHAR name[64]; UINT32 *idx; UINT32 n, cap; } fam_rec;

typedef struct {
    obj       o;
    font_rec *fonts;
    UINT32    nfonts, capfonts;
    fam_rec  *fams;
    UINT32    nfams, capfams;
} fcoll;

static void *cache_lock;        /* SRWLOCK for every font_rec's file/face */

static void fcoll_destroy(obj *o)
{
    fcoll *c = (fcoll *)o;
    for (UINT32 i = 0; i < c->nfonts; i++) {
        if (c->fonts[i].face) obj_release(&c->fonts[i].face->o);
        if (c->fonts[i].file) obj_release(&c->fonts[i].file->o);
    }
    for (UINT32 i = 0; i < c->nfams; i++) heap_free(c->fams[i].idx);
    heap_free(c->fonts);
    heap_free(c->fams);
}

static void *grow(void *p, UINT32 *cap, UINT32 need, SIZE_T elem)
{
    if (need <= *cap) return p;
    UINT32 nc = *cap ? *cap * 2 : 16;
    while (nc < need) nc *= 2;
    void *q = heap_zalloc(nc * elem);
    if (!q) return NULL;
    if (p) { memcpy(q, p, *cap * elem); heap_free(p); }
    *cap = nc;
    return q;
}

static int coll_add(fcoll *c, const font_rec *r)
{
    font_rec *f = grow(c->fonts, &c->capfonts, c->nfonts + 1, sizeof *f);
    if (!f) return 0;
    c->fonts = f;
    UINT32 fi = c->nfonts++;
    c->fonts[fi] = *r;
    UINT32 k = 0;
    while (k < c->nfams && !wieq(c->fams[k].name, r->family)) k++;
    if (k == c->nfams) {
        fam_rec *fa = grow(c->fams, &c->capfams, c->nfams + 1, sizeof *fa);
        if (!fa) return 0;
        c->fams = fa;
        memcpy(c->fams[k].name, r->family, sizeof r->family);
        c->nfams++;
    }
    fam_rec *fam = &c->fams[k];
    UINT32 *ix = grow(fam->idx, &fam->cap, fam->n + 1, sizeof *ix);
    if (!ix) return 0;
    fam->idx = ix;
    fam->idx[fam->n++] = fi;
    return 1;
}

static HRESULT rec_face(font_rec *r, fface **out)
{
    HRESULT hr = S_OK;
    AcquireSRWLockExclusive(&cache_lock);
    if (!r->face) {
        if (!r->file) hr = ffile_from_path(r->path, &r->file);
        if (SUCCEEDED(hr)) hr = fface_new(r->file, r->index, 0, &r->face);
    }
    if (SUCCEEDED(hr)) { obj_addref(&r->face->o); *out = r->face; }
    ReleaseSRWLockExclusive(&cache_lock);
    return hr;
}

static void rec_from_face(font_rec *r, const wb_dw_face *i)
{
    utf8_to_w(i->family, r->family, 64);
    utf8_to_w(i->style_name, r->face_name, 64);
    utf8_to_w(i->postscript, r->ps, 64);
    r->weight = i->weight;
    r->style = i->style;
    r->stretch = i->stretch ? i->stretch : 5;
}

/* ---- IDWriteFont ---- */

typedef struct { obj o; fcoll *coll; UINT32 fi, sims; } dfont;
static HRESULT family_new(fcoll *c, UINT32 k, void **out);

static void dfont_destroy(obj *o) { obj_release(&((dfont *)o)->coll->o); }
static font_rec *frec(dfont *f) { return &f->coll->fonts[f->fi]; }

static HRESULT __stdcall fo_GetFontFamily(dfont *f, void **out)
{
    for (UINT32 k = 0; k < f->coll->nfams; k++)
        if (wieq(f->coll->fams[k].name, frec(f)->family)) return family_new(f->coll, k, out);
    return E_FAIL;
}
static UINT32 __stdcall fo_GetWeight(dfont *f)  { return f->sims & 1 ? 700 : frec(f)->weight; }
static UINT32 __stdcall fo_GetStretch(dfont *f) { return frec(f)->stretch; }
static UINT32 __stdcall fo_GetStyle(dfont *f)   { return f->sims & 2 ? 1 : frec(f)->style; }
static BOOL   __stdcall fo_IsSymbolFont(dfont *f) { (void)f; return FALSE; }
static HRESULT __stdcall fo_GetFaceNames(dfont *f, void **out)
{
    *out = lstrings_new(frec(f)->face_name[0] ? frec(f)->face_name : (const WCHAR *)L"Regular");
    return *out ? S_OK : E_OUTOFMEMORY;
}

/* DWRITE_INFORMATIONAL_STRING_ID: 11 WIN32_FAMILY_NAMES, 12 WIN32_SUBFAMILY,
 * 13 PREFERRED_FAMILY, 14 PREFERRED_SUBFAMILY, 16 FULL_NAME, 17 POSTSCRIPT_NAME */
static HRESULT __stdcall fo_GetInformationalStrings(dfont *f, UINT32 id, void **out, BOOL *exists)
{
    font_rec *r = frec(f);
    WCHAR buf[130];
    const WCHAR *s = NULL;
    switch (id) {
    case 11: case 13: s = r->family; break;
    case 12: case 14: s = r->face_name; break;
    case 16: {
        UINT32 n = wlen(r->family), m = wlen(r->face_name);
        memcpy(buf, r->family, n * 2);
        static const WCHAR regular[] = { 'R','e','g','u','l','a','r',0 };
        if (m && !wieq(r->face_name, regular) && n + m + 1 < 129) { buf[n++] = ' '; memcpy(buf + n, r->face_name, m * 2); n += m; }
        buf[n] = 0;
        s = buf;
        break;
    }
    case 17: s = r->ps[0] ? r->ps : NULL; break;
    }
    *out = NULL;
    *exists = s != NULL;
    if (!s) return S_OK;
    *out = lstrings_new(s);
    return *out ? S_OK : E_OUTOFMEMORY;
}
static UINT32 __stdcall fo_GetSimulations(dfont *f) { return f->sims; }
static void __stdcall fo_GetMetrics(dfont *f, DWRITE_FONT_METRICS *m)
{
    fface *face;
    memset(m, 0, sizeof *m);
    if (SUCCEEDED(rec_face(frec(f), &face))) { metrics_of(&face->info, m); obj_release(&face->o); }
}
static HRESULT __stdcall fo_HasCharacter(dfont *f, UINT32 ch, BOOL *has)
{
    fface *face;
    *has = FALSE;
    HRESULT hr = rec_face(frec(f), &face);
    if (FAILED(hr)) return hr;
    UINT16 g = 0;
    fc_GetGlyphIndices(face, &ch, 1, &g);
    *has = g != 0;
    obj_release(&face->o);
    return S_OK;
}
static HRESULT __stdcall fo_CreateFontFace(dfont *f, void **out)
{
    if (!f->sims) return rec_face(frec(f), (fface **)out);
    font_rec *r = frec(f);
    HRESULT hr = S_OK;
    AcquireSRWLockExclusive(&cache_lock);
    if (!r->file) hr = ffile_from_path(r->path, &r->file);
    ReleaseSRWLockExclusive(&cache_lock);
    return SUCCEEDED(hr) ? fface_new(r->file, r->index, f->sims, (fface **)out) : hr;
}
static void *fo_vtbl[] = { IUNK, fo_GetFontFamily, fo_GetWeight, fo_GetStretch, fo_GetStyle, fo_IsSymbolFont,
                           fo_GetFaceNames, fo_GetInformationalStrings, fo_GetSimulations, fo_GetMetrics,
                           fo_HasCharacter, fo_CreateFontFace };

static HRESULT font_new(fcoll *c, UINT32 fi, UINT32 sims, void **out)
{
    dfont *f = obj_new(sizeof *f, fo_vtbl, dfont_destroy, &IID_IDWriteFont, NULL, NULL);
    if (!f) return E_OUTOFMEMORY;
    obj_addref(&c->o);
    f->coll = c;
    f->fi = fi;
    f->sims = sims;
    *out = f;
    return S_OK;
}

/* DWrite's matching: style first, then stretch, then weight; a missing
 * bold or italic is simulated */
static UINT32 best_match(fcoll *c, const fam_rec *fam, UINT32 weight, UINT32 stretch, UINT32 style, UINT32 *sims)
{
    UINT32 best = fam->idx[0];
    int64_t best_score = -1;
    for (UINT32 i = 0; i < fam->n; i++) {
        const font_rec *r = &c->fonts[fam->idx[i]];
        int64_t s = 0;
        s += r->style == style ? 0 : (style && r->style) ? 1 : 2;
        s = s * 16 + (r->stretch > stretch ? r->stretch - stretch : stretch - r->stretch);
        UINT32 dw = r->weight > weight ? r->weight - weight : weight - r->weight;
        if (weight >= 500 ? r->weight < weight : r->weight > weight) dw += 1000;     /* prefer the requested side */
        s = s * 4096 + dw;
        if (best_score < 0 || s < best_score) { best_score = s; best = fam->idx[i]; }
    }
    const font_rec *r = &c->fonts[best];
    *sims = 0;
    if (weight >= 600 && r->weight < 500) *sims |= 1;
    if (style && !r->style) *sims |= 2;
    return best;
}

/* ---- IDWriteFontList / IDWriteFontFamily ---- */

typedef struct { obj o; fcoll *coll; UINT32 fam; UINT32 *idx; UINT32 n; } dlist;

static void dlist_destroy(obj *o)
{
    dlist *l = (dlist *)o;
    heap_free(l->idx);
    obj_release(&l->coll->o);
}
static HRESULT __stdcall fl_GetFontCollection(dlist *l, void **out) { obj_addref(&l->coll->o); *out = l->coll; return S_OK; }
static UINT32 __stdcall fl_GetFontCount(dlist *l) { return l->n; }
static HRESULT __stdcall fl_GetFont(dlist *l, UINT32 i, void **out)
{
    if (i >= l->n) return E_INVALIDARG;
    return font_new(l->coll, l->idx[i], 0, out);
}
static HRESULT __stdcall fa_GetFamilyNames(dlist *l, void **out)
{
    *out = lstrings_new(l->coll->fams[l->fam].name);
    return *out ? S_OK : E_OUTOFMEMORY;
}
static HRESULT __stdcall fa_GetFirstMatchingFont(dlist *l, UINT32 weight, UINT32 stretch, UINT32 style, void **out)
{
    UINT32 sims, fi = best_match(l->coll, &l->coll->fams[l->fam], weight, stretch, style, &sims);
    return font_new(l->coll, fi, sims, out);
}
static HRESULT list_new(fcoll *c, UINT32 fam, const UINT32 *idx, UINT32 n, int family, void **out);
static HRESULT __stdcall fa_GetMatchingFonts(dlist *l, UINT32 weight, UINT32 stretch, UINT32 style, void **out)
{
    /* the best match first, then the rest */
    fam_rec *fam = &l->coll->fams[l->fam];
    UINT32 sims, best = best_match(l->coll, fam, weight, stretch, style, &sims);
    UINT32 *idx = heap_alloc(fam->n * sizeof *idx);
    if (!idx) return E_OUTOFMEMORY;
    UINT32 n = 0;
    idx[n++] = best;
    for (UINT32 i = 0; i < fam->n; i++) if (fam->idx[i] != best) idx[n++] = fam->idx[i];
    HRESULT hr = list_new(l->coll, l->fam, idx, n, 0, out);
    heap_free(idx);
    return hr;
}
static void *fl_vtbl[] = { IUNK, fl_GetFontCollection, fl_GetFontCount, fl_GetFont };
static void *fa_vtbl[] = { IUNK, fl_GetFontCollection, fl_GetFontCount, fl_GetFont, fa_GetFamilyNames,
                           fa_GetFirstMatchingFont, fa_GetMatchingFonts };

static HRESULT list_new(fcoll *c, UINT32 fam, const UINT32 *idx, UINT32 n, int family, void **out)
{
    dlist *l = obj_new(sizeof *l, family ? fa_vtbl : fl_vtbl, dlist_destroy,
                       family ? &IID_IDWriteFontFamily : &IID_IDWriteFontList, family ? &IID_IDWriteFontList : NULL, NULL);
    if (!l) return E_OUTOFMEMORY;
    l->idx = heap_alloc((n ? n : 1) * sizeof *idx);
    if (!l->idx) { heap_free(l); return E_OUTOFMEMORY; }
    memcpy(l->idx, idx, n * sizeof *idx);
    l->n = n;
    l->fam = fam;
    obj_addref(&c->o);
    l->coll = c;
    *out = l;
    return S_OK;
}

static HRESULT family_new(fcoll *c, UINT32 k, void **out)
{
    return list_new(c, k, c->fams[k].idx, c->fams[k].n, 1, out);
}

/* ---- IDWriteFontCollection ---- */

static UINT32 __stdcall co_GetFontFamilyCount(fcoll *c) { return c->nfams; }
static HRESULT __stdcall co_GetFontFamily(fcoll *c, UINT32 i, void **out)
{
    if (i >= c->nfams) return E_INVALIDARG;
    return family_new(c, i, out);
}
static UINT32 system_alias(fcoll *c, const WCHAR *name);

static HRESULT __stdcall co_FindFamilyName(fcoll *c, const WCHAR *name, UINT32 *idx, BOOL *exists)
{
    for (UINT32 k = 0; name && k < c->nfams; k++)
        if (wieq(c->fams[k].name, name)) { *idx = k; *exists = TRUE; return S_OK; }
    UINT32 k = name ? system_alias(c, name) : 0xFFFFFFFF;
    if (k != 0xFFFFFFFF) { *idx = k; *exists = TRUE; return S_OK; }
    *idx = 0xFFFFFFFF;
    *exists = FALSE;
    return S_OK;
}

static int keys_eq(const uint8_t *a, const uint8_t *b, UINT32 n) { while (n--) if (*a++ != *b++) return 0; return 1; }

static int same_file(ffile *a, ffile *b)
{
    if (a == b) return 1;
    return a && b && a->loader == b->loader && a->key_size == b->key_size &&
           keys_eq(a->key, b->key, a->key_size);
}

static HRESULT __stdcall co_GetFontFromFontFace(fcoll *c, fface *face, void **out)
{
    *out = NULL;
    if (!face) return E_INVALIDARG;
    for (UINT32 i = 0; i < c->nfonts; i++) {
        font_rec *r = &c->fonts[i];
        if (r->index != face->index) continue;
        if (r->file ? same_file(r->file, face->file)
                    : face->file->loader == &local_loader && wieq((const WCHAR *)face->file->key, r->path))
            return font_new(c, i, face->sims, out);
    }
    return DWRITE_E_NOFONT;
}
static void *co_vtbl[] = { IUNK, co_GetFontFamilyCount, co_GetFontFamily, co_FindFamilyName, co_GetFontFromFontFace };

static fcoll *coll_new(void)
{
    return obj_new(sizeof(fcoll), co_vtbl, fcoll_destroy, &IID_IDWriteFontCollection, NULL, NULL);
}

/* the system collection, built once from fontconfig */
static fcoll *system_coll;

static fcoll *get_system(void)
{
    AcquireSRWLockExclusive(&cache_lock);
    if (!system_coll) {
        fcoll *c = coll_new();
        wb_dw_list l = { NULL, 0, 0 };
        if (c && !unix_call(WB_DW_LIST, &l) && l.count) {
            l.entries = heap_alloc(l.count * sizeof *l.entries);
            l.cap = l.count;
            if (l.entries && !unix_call(WB_DW_LIST, &l)) {
                for (UINT32 i = 0; i < l.count && i < l.cap; i++) {
                    wb_dw_entry *e = &l.entries[i];
                    font_rec r;
                    memset(&r, 0, sizeof r);
                    unix_to_dos(e->path, r.path, 300);
                    r.index = e->index;
                    r.weight = e->weight;
                    r.style = e->style;
                    r.stretch = e->stretch;
                    utf8_to_w(e->family, r.family, 64);
                    utf8_to_w(e->style_name, r.face_name, 64);
                    coll_add(c, &r);
                }
            }
            heap_free(l.entries);
        }
        system_coll = c;
    }
    fcoll *c = system_coll;
    if (c) obj_addref(&c->o);
    ReleaseSRWLockExclusive(&cache_lock);
    return c;
}

/* a font file joins a custom collection: one record per face */
static void coll_add_file(fcoll *c, ffile *file)
{
    BOOL ok;
    UINT32 ft, fty, n;
    ff_Analyze(file, &ok, &ft, &fty, &n);
    for (UINT32 i = 0; ok && i < n; i++) {
        fface *face;
        if (FAILED(fface_new(file, i, 0, &face))) continue;
        font_rec r;
        memset(&r, 0, sizeof r);
        obj_addref(&file->o);
        r.file = file;
        r.index = i;
        r.face = face;
        rec_from_face(&r, &face->info);
        if (!r.family[0]) { obj_release(&face->o); obj_release(&file->o); continue; }
        coll_add(c, &r);
    }
}

/* ======================================================================
 * Rendering params
 * ====================================================================== */

GUIDDEF(IID_IDWriteRenderingParams1, 0x94413cf4, 0xa6fc, 0x4248, 0x8b, 0x50, 0x66, 0x74, 0x34, 0x8f, 0xca, 0xd3);
GUIDDEF(IID_IDWriteRenderingParams2, 0xf9d711c3, 0x9777, 0x40ae, 0x87, 0xe8, 0x3e, 0x5a, 0xf9, 0xbf, 0x09, 0x48);

typedef struct { obj o; FLOAT gamma, contrast, gray_contrast, cleartype; UINT32 geometry, mode, gridfit; } rparams;

static FLOAT  __stdcall rp_GetGamma(rparams *p)                    { return p->gamma; }
static FLOAT  __stdcall rp_GetEnhancedContrast(rparams *p)         { return p->contrast; }
static FLOAT  __stdcall rp_GetClearTypeLevel(rparams *p)           { return p->cleartype; }
static UINT32 __stdcall rp_GetPixelGeometry(rparams *p)            { return p->geometry; }
static UINT32 __stdcall rp_GetRenderingMode(rparams *p)            { return p->mode; }
static FLOAT  __stdcall rp_GetGrayscaleEnhancedContrast(rparams *p) { return p->gray_contrast; }
static UINT32 __stdcall rp_GetGridFitMode(rparams *p)              { return p->gridfit; }
static void *rp_vtbl[] = { IUNK, rp_GetGamma, rp_GetEnhancedContrast, rp_GetClearTypeLevel, rp_GetPixelGeometry,
                           rp_GetRenderingMode, rp_GetGrayscaleEnhancedContrast, rp_GetGridFitMode };

/* grayscale by default (ClearType level 0): no subpixel order to guess */
static HRESULT rparams_new(FLOAT gamma, FLOAT contrast, FLOAT gray, FLOAT ct, UINT32 geom, UINT32 mode, UINT32 grid,
                           void **out)
{
    rparams *p = obj_new(sizeof *p, rp_vtbl, NULL, &IID_IDWriteRenderingParams, &IID_IDWriteRenderingParams1,
                         &IID_IDWriteRenderingParams2);
    if (!p) return E_OUTOFMEMORY;
    p->gamma = gamma;
    p->contrast = contrast;
    p->gray_contrast = gray;
    p->cleartype = ct;
    p->geometry = geom;
    p->mode = mode;
    p->gridfit = grid;
    *out = p;
    return S_OK;
}
static HRESULT rparams_default(void **out) { return rparams_new(1.8f, 0.5f, 1.0f, 0.0f, 0, 0, 0, out); }

/* ======================================================================
 * Glyph run analysis: glyphs rendered on the host, composed into one
 * coverage buffer
 * ====================================================================== */

typedef struct {
    fface *fontFace;
    FLOAT fontEmSize;
    UINT32 glyphCount;
    const UINT16 *glyphIndices;
    const FLOAT *glyphAdvances;
    const DWRITE_GLYPH_OFFSET *glyphOffsets;
    BOOL isSideways;
    UINT32 bidiLevel;
} DWRITE_GLYPH_RUN;

typedef struct {
    obj      o;
    RECT     bounds;
    uint8_t *cov;               /* bounds-sized, 8-bit */
    int      kind;              /* 0 aliased 1x1 (0/255), 1 grayscale in 1x1, 2 ClearType 3x1 */
} ganalysis;

static void ga_destroy(obj *o) { heap_free(((ganalysis *)o)->cov); }

static int ga_has(ganalysis *a, UINT32 type) { return type == 1 ? a->kind == 2 : a->kind != 2; }

static HRESULT __stdcall ga_GetAlphaTextureBounds(ganalysis *a, UINT32 type, RECT *r)
{
    if (type > 1) return E_INVALIDARG;
    if (ga_has(a, type)) *r = a->bounds;
    else memset(r, 0, sizeof *r);
    return S_OK;
}

static HRESULT __stdcall ga_CreateAlphaTexture(ganalysis *a, UINT32 type, const RECT *r, BYTE *out, UINT32 size)
{
    if (type > 1 || !r) return E_INVALIDARG;
    UINT32 bpp = type == 1 ? 3 : 1;
    LONG w = r->right - r->left, h = r->bottom - r->top;
    if (w <= 0 || h <= 0) return S_OK;
    if ((UINT64)w * h * bpp > size) return E_NOT_SUFFICIENT_BUFFER_;
    memset(out, 0, (SIZE_T)w * h * bpp);
    if (!ga_has(a, type) || !a->cov) return S_OK;
    LONG bw = a->bounds.right - a->bounds.left;
    for (LONG y = 0; y < h; y++) {
        LONG sy = r->top + y;
        if (sy < a->bounds.top || sy >= a->bounds.bottom) continue;
        for (LONG x = 0; x < w; x++) {
            LONG sx = r->left + x;
            if (sx < a->bounds.left || sx >= a->bounds.right) continue;
            uint8_t v = a->cov[(SIZE_T)(sy - a->bounds.top) * bw + (sx - a->bounds.left)];
            BYTE *d = out + ((SIZE_T)y * w + x) * bpp;
            for (UINT32 k = 0; k < bpp; k++) d[k] = v;
        }
    }
    return S_OK;
}

static HRESULT __stdcall ga_GetAlphaBlendParams(ganalysis *a, rparams *p, FLOAT *gamma, FLOAT *contrast, FLOAT *ct)
{
    (void)a;
    *gamma = p ? p->gamma : 1.8f;
    *contrast = p ? p->contrast : 0.5f;
    *ct = p ? p->cleartype : 0.0f;
    return S_OK;
}
static void *ga_vtbl[] = { IUNK, ga_GetAlphaTextureBounds, ga_CreateAlphaTexture, ga_GetAlphaBlendParams };

typedef struct { LONG x, y; wb_dw_render r; } placed;

static LONG round_f(FLOAT v) { return (LONG)(v >= 0 ? v + 0.5f : v - 0.5f); }

static HRESULT analysis_new(const DWRITE_GLYPH_RUN *run, FLOAT ppd, const DWRITE_MATRIX *m, UINT32 mode, UINT32 aa,
                            FLOAT bx, FLOAT by, void **out)
{
    if (!run || !run->fontFace) return E_INVALIDARG;
    ganalysis *a = obj_new(sizeof *a, ga_vtbl, ga_destroy, &IID_IDWriteGlyphRunAnalysis, NULL, NULL);
    if (!a) return E_OUTOFMEMORY;
    a->kind = mode == 1 ? 0 : aa == 1 ? 1 : 2;          /* ALIASED; DWRITE_TEXT_ANTIALIAS_MODE_GRAYSCALE */
    DWRITE_MATRIX id = { 1, 0, 0, 1, 0, 0 };
    if (!m) m = &id;
    fface *face = run->fontFace;
    UINT32 n = run->glyphCount;
    placed *pl = heap_zalloc((n ? n : 1) * sizeof *pl);
    if (!pl) { obj_release(&a->o); return E_OUTOFMEMORY; }
    FLOAT pen = 0, scale = run->fontEmSize / (FLOAT)face->info.units_per_em;
    int rtl = run->bidiLevel & 1, any = 0;
    LONG l = 0, t = 0, r = 0, b = 0;
    for (UINT32 g = 0; g < n; g++) {
        FLOAT adv = run->glyphAdvances ? run->glyphAdvances[g] : 0;
        if (!run->glyphAdvances) {
            wb_dw_glyph_metrics gm;
            wb_dw_gmetrics q = { face->info.handle, &run->glyphIndices[g], 1, &gm };
            if (!unix_call(WB_DW_GLYPH_METRICS, &q)) adv = (FLOAT)gm.advance_width * scale;
        }
        FLOAT x = bx + (rtl ? pen - adv : pen), y = by;
        if (run->glyphOffsets) {
            x += rtl ? -run->glyphOffsets[g].advanceOffset : run->glyphOffsets[g].advanceOffset;
            y -= run->glyphOffsets[g].ascenderOffset;
        }
        pen += rtl ? -adv : adv;
        placed *p = &pl[g];
        p->x = round_f((x * m->m11 + y * m->m21) * ppd + m->dx * ppd);
        p->y = round_f((x * m->m12 + y * m->m22) * ppd + m->dy * ppd);
        p->r.handle = face->info.handle;
        p->r.glyph = run->glyphIndices[g];
        p->r.simulations = (face->sims & 1 ? WB_DW_SIM_BOLD : 0) | (face->sims & 2 ? WB_DW_SIM_OBLIQUE : 0);
        p->r.aliased = a->kind == 0;
        p->r.em_px = run->fontEmSize * ppd;
        p->r.m[0] = m->m11; p->r.m[1] = m->m12; p->r.m[2] = m->m21; p->r.m[3] = m->m22;
        if (unix_call(WB_DW_GLYPH_RENDER, &p->r) || p->r.width <= 0 || p->r.height <= 0) { p->r.width = 0; continue; }
        LONG gl = p->x + p->r.left, gt = p->y + p->r.top, gr = gl + p->r.width, gb = gt + p->r.height;
        if (!any) { l = gl; t = gt; r = gr; b = gb; any = 1; }
        else { if (gl < l) l = gl; if (gt < t) t = gt; if (gr > r) r = gr; if (gb > b) b = gb; }
    }
    if (any && (UINT64)(r - l) * (b - t) <= 64u * 1024 * 1024) {
        a->bounds.left = l; a->bounds.top = t; a->bounds.right = r; a->bounds.bottom = b;
        LONG bw = r - l;
        a->cov = heap_zalloc((SIZE_T)bw * (b - t));
        uint8_t *tmp = NULL;
        UINT32 tcap = 0;
        for (UINT32 g = 0; a->cov && g < n; g++) {
            placed *p = &pl[g];
            if (p->r.width <= 0) continue;
            UINT32 need = (UINT32)p->r.width * (UINT32)p->r.height;
            if (need > tcap) { heap_free(tmp); tcap = need; tmp = heap_alloc(tcap); if (!tmp) break; }
            p->r.bits = tmp;
            p->r.cap = tcap;
            if (unix_call(WB_DW_GLYPH_RENDER, &p->r)) continue;
            LONG ox = p->x + p->r.left - l, oy = p->y + p->r.top - t;
            for (LONG yy = 0; yy < p->r.height; yy++) {
                uint8_t *d = a->cov + (SIZE_T)(oy + yy) * bw + ox;
                const uint8_t *s = tmp + (SIZE_T)yy * p->r.width;
                for (LONG xx = 0; xx < p->r.width; xx++) {
                    UINT32 v = (UINT32)d[xx] + s[xx];
                    d[xx] = (uint8_t)(v > 255 ? 255 : v);
                }
            }
        }
        heap_free(tmp);
    }
    heap_free(pl);
    *out = a;
    return S_OK;
}

/* ======================================================================
 * System font fallback (IDWriteFontFallback): fontconfig picks the font
 * that has the character; the run grows while that font covers the text
 * ====================================================================== */

static UINT32 next_cp(const WCHAR *s, UINT32 len, UINT32 *used)
{
    UINT32 c = s[0];
    *used = 1;
    if (c >= 0xD800 && c < 0xDC00 && len > 1 && s[1] >= 0xDC00 && s[1] < 0xE000) {
        c = 0x10000 + ((c - 0xD800) << 10) + (s[1] - 0xDC00);
        *used = 2;
    }
    return c;
}

/* the font record of the system collection for a fontconfig path + index */
static UINT32 find_rec(fcoll *c, const char *upath, UINT32 index)
{
    WCHAR path[300];
    unix_to_dos(upath, path, 300);
    for (UINT32 i = 0; i < c->nfonts; i++)
        if (c->fonts[i].index == index && wieq(c->fonts[i].path, path)) return i;
    return 0xFFFFFFFF;
}

/* The core Windows families exist in the system collection under their own
 * names, as the host family fontconfig substitutes for them. Programs take
 * them for granted: Skia's default typeface is the NONCLIENTMETRICS message
 * font ("Segoe UI"), and Chromium recurses without end when it is missing. */
static UINT32 system_alias(fcoll *c, const WCHAR *name)
{
    static const char *const core[] = {
        "Segoe UI", "Segoe UI Variable", "Segoe UI Emoji", "Segoe UI Symbol", "Tahoma", "Arial",
        "Microsoft Sans Serif", "MS Shell Dlg", "MS Shell Dlg 2", "Times New Roman", "Courier New",
        "Consolas", "Lucida Console", "Calibri", "Verdana", "Georgia", "Trebuchet MS", "Cambria",
        "Cascadia Code", "Cascadia Mono",
    };
    if (c != system_coll) return 0xFFFFFFFF;
    char a[64];
    if (!WideCharToMultiByte(65001, 0, name, -1, a, sizeof a, NULL, NULL)) return 0xFFFFFFFF;
    int known = 0;
    for (unsigned i = 0; i < sizeof core / sizeof *core && !known; i++) {
        const char *x = core[i], *y = a;
        while (*x && *y && (*x | 0x20) == (*y | 0x20)) x++, y++;
        known = !*x && !*y;
    }
    if (!known) return 0xFFFFFFFF;
    wb_dw_fallback fb;
    memset(&fb, 0, sizeof fb);
    fb.codepoint = 'A';
    fb.weight = 400;
    memcpy(fb.family, a, sizeof fb.family - 1 < sizeof a ? sizeof fb.family - 1 : sizeof a);
    if (unix_call(WB_DW_FALLBACK, &fb)) return 0xFFFFFFFF;
    UINT32 fi = find_rec(c, fb.path, fb.index);
    if (fi == 0xFFFFFFFF) return 0xFFFFFFFF;
    for (UINT32 k = 0; k < c->nfams; k++)
        if (wieq(c->fams[k].name, c->fonts[fi].family)) return k;
    return 0xFFFFFFFF;
}

static int rec_has(font_rec *r, UINT32 cp)
{
    fface *face;
    if (FAILED(rec_face(r, &face))) return 0;
    UINT16 g = 0;
    fc_GetGlyphIndices(face, &cp, 1, &g);
    obj_release(&face->o);
    return g != 0;
}

static HRESULT __stdcall fb_MapCharacters(obj *self, void *source, UINT32 pos, UINT32 len, fcoll *base,
                                          const WCHAR *family, UINT32 weight, UINT32 style, UINT32 stretch,
                                          UINT32 *mapped_len, void **mapped_font, FLOAT *scale)
{
    (void)self; (void)base; (void)stretch;
    *mapped_len = len;
    *mapped_font = NULL;
    *scale = 1.0f;
    if (!source || !len) return E_INVALIDARG;
    const WCHAR *text = NULL;
    UINT32 tlen = 0;
    HRESULT hr = VCALL(source, 3, HRESULT (*)(void *, UINT32, const WCHAR **, UINT32 *), pos, &text, &tlen);
    if (FAILED(hr) || !text || !tlen) return hr;
    if (tlen > len) tlen = len;
    UINT32 used, cp = next_cp(text, tlen, &used);
    wb_dw_fallback fb;
    memset(&fb, 0, sizeof fb);
    fb.codepoint = cp;
    fb.weight = (uint16_t)weight;
    fb.style = (uint8_t)style;
    if (family) WideCharToMultiByte(65001, 0, family, -1, fb.family, sizeof fb.family - 1, NULL, NULL);
    fcoll *sys = get_system();
    if (!sys) return E_OUTOFMEMORY;
    UINT32 fi = unix_call(WB_DW_FALLBACK, &fb) ? 0xFFFFFFFF : find_rec(sys, fb.path, fb.index);
    if (fi == 0xFFFFFFFF) {                       /* nothing has it: one character, no font */
        *mapped_len = used;
        obj_release(&sys->o);
        return S_OK;
    }
    UINT32 n = used;
    while (n < tlen) {
        UINT32 u, c2 = next_cp(text + n, tlen - n, &u);
        if (!rec_has(&sys->fonts[fi], c2)) break;
        n += u;
    }
    *mapped_len = n;
    UINT32 sims = 0;
    if (weight >= 600 && sys->fonts[fi].weight < 500) sims |= 1;
    if (style && !sys->fonts[fi].style) sims |= 2;
    hr = font_new(sys, fi, sims, mapped_font);
    obj_release(&sys->o);
    return hr;
}
static HRESULT __stdcall st_qi(obj *o, REFIID iid, void **out) { return obj_qi(o, iid, out); }
static ULONG __stdcall st_addref(obj *o) { (void)o; return 2; }
static ULONG __stdcall st_release(obj *o) { (void)o; return 1; }
static void *fb_vtbl[] = { st_qi, st_addref, st_release, fb_MapCharacters };
static obj fallback_obj = { fb_vtbl, 1, NULL, { &IID_IDWriteFontFallback, 0, 0, 0 } };

/* ======================================================================
 * GDI interop
 * ====================================================================== */

static const WCHAR *gdi_generic(const WCHAR *name)
{
    static const WCHAR sans[] = { 's','a','n','s','-','s','e','r','i','f',0 };
    return name[0] ? name : sans;
}

static HRESULT __stdcall gi_CreateFontFromLOGFONT(obj *self, const LOGFONTW *lf, void **out)
{
    (void)self;
    *out = NULL;
    if (!lf) return E_INVALIDARG;
    fcoll *sys = get_system();
    if (!sys) return E_OUTOFMEMORY;
    UINT32 weight = lf->lfWeight ? (UINT32)lf->lfWeight : 400, style = lf->lfItalic ? 2 : 0;
    UINT32 idx;
    BOOL exists;
    co_FindFamilyName(sys, lf->lfFaceName, &idx, &exists);
    HRESULT hr;
    if (exists) {
        UINT32 sims, fi = best_match(sys, &sys->fams[idx], weight, 5, style, &sims);
        hr = font_new(sys, fi, sims, out);
    } else {                                     /* the closest family fontconfig knows */
        wb_dw_fallback fb;
        memset(&fb, 0, sizeof fb);
        fb.codepoint = 'A';
        fb.weight = (uint16_t)weight;
        fb.style = (uint8_t)style;
        WideCharToMultiByte(65001, 0, gdi_generic(lf->lfFaceName), -1, fb.family, sizeof fb.family - 1, NULL, NULL);
        UINT32 fi = unix_call(WB_DW_FALLBACK, &fb) ? 0xFFFFFFFF : find_rec(sys, fb.path, fb.index);
        hr = fi == 0xFFFFFFFF ? DWRITE_E_NOFONT : font_new(sys, fi, 0, out);
    }
    obj_release(&sys->o);
    return hr;
}

static void logfont_of(const WCHAR *family, UINT32 weight, UINT32 style, LOGFONTW *lf)
{
    memset(lf, 0, sizeof *lf);
    lf->lfWeight = (LONG)weight;
    lf->lfItalic = style != 0;
    lf->lfCharSet = 1;                           /* DEFAULT_CHARSET */
    lf->lfOutPrecision = 4;                      /* OUT_TT_PRECIS */
    UINT32 n = wlen(family);
    if (n > 31) n = 31;
    memcpy(lf->lfFaceName, family, n * 2);
}

static HRESULT __stdcall gi_ConvertFontToLOGFONT(obj *self, dfont *f, LOGFONTW *lf, BOOL *is_system)
{
    (void)self;
    if (!f || !lf) return E_INVALIDARG;
    logfont_of(frec(f)->family, fo_GetWeight(f), fo_GetStyle(f), lf);
    if (is_system) *is_system = TRUE;
    return S_OK;
}

static HRESULT __stdcall gi_ConvertFontFaceToLOGFONT(obj *self, fface *face, LOGFONTW *lf)
{
    (void)self;
    if (!face || !lf) return E_INVALIDARG;
    WCHAR fam[64];
    utf8_to_w(face->info.family, fam, 64);
    logfont_of(fam, face->sims & 1 ? 700 : face->info.weight, face->sims & 2 ? 1 : face->info.style, lf);
    return S_OK;
}
static void *gi_vtbl[] = { st_qi, st_addref, st_release, gi_CreateFontFromLOGFONT, gi_ConvertFontToLOGFONT,
                           gi_ConvertFontFaceToLOGFONT, NI, NI };
static obj gdi_interop = { gi_vtbl, 1, NULL, { &IID_IDWriteGdiInterop, 0, 0, 0 } };

/* ======================================================================
 * The factory
 * ====================================================================== */

typedef struct { obj o; } factory;

static HRESULT __stdcall fa1_GetSystemFontCollection(factory *f, void **out, BOOL check)
{
    (void)f; (void)check;
    fcoll *c = get_system();
    *out = c;
    return c ? S_OK : E_OUTOFMEMORY;
}

static HRESULT __stdcall fa1_CreateCustomFontCollection(factory *f, void *loader, const void *key, UINT32 size,
                                                        void **out)
{
    *out = NULL;
    if (!loader) return E_INVALIDARG;
    void *en = NULL;
    HRESULT hr = VCALL(loader, 3, HRESULT (*)(void *, void *, const void *, UINT32, void **), f, key, size, &en);
    if (FAILED(hr)) return hr;
    fcoll *c = coll_new();
    if (!c) { com_release(en); return E_OUTOFMEMORY; }
    for (;;) {
        BOOL has = FALSE;
        if (FAILED(VCALL(en, 3, HRESULT (*)(void *, BOOL *), &has)) || !has) break;
        void *file = NULL;
        if (FAILED(VCALL(en, 4, HRESULT (*)(void *, void **), &file)) || !file) continue;
        if (((COMOBJ *)file)->vtbl == ff_vtbl) coll_add_file(c, file);
        com_release(file);
    }
    com_release(en);
    *out = c;
    return S_OK;
}

static HRESULT __stdcall fa1_RegisterLoader(factory *f, void *loader) { (void)f; return loader ? S_OK : E_INVALIDARG; }

static HRESULT __stdcall fa1_CreateFontFileReference(factory *f, const WCHAR *path, const FILETIME *t, void **out)
{
    (void)f; (void)t;
    *out = NULL;
    if (!path) return E_INVALIDARG;
    fstream *s;
    HRESULT hr = stream_open(path, &s);                   /* fails now if the file is missing, like Windows */
    if (FAILED(hr)) return hr;
    obj_release(&s->o);
    return ffile_from_path(path, (ffile **)out);
}

static HRESULT __stdcall fa1_CreateCustomFontFileReference(factory *f, const void *key, UINT32 size, void *loader,
                                                           void **out)
{
    (void)f;
    *out = NULL;
    if (!loader) return E_INVALIDARG;
    return ffile_new(key, size, loader, (ffile **)out);
}

static HRESULT __stdcall fa1_CreateFontFace(factory *f, UINT32 type, UINT32 nfiles, ffile *const *files, UINT32 index,
                                            UINT32 sims, void **out)
{
    (void)f; (void)type;
    *out = NULL;
    if (!nfiles || !files || !files[0]) return E_INVALIDARG;
    if (((COMOBJ *)files[0])->vtbl != ff_vtbl) return E_INVALIDARG;
    return fface_new(files[0], index, sims, (fface **)out);
}

static HRESULT __stdcall fa1_CreateRenderingParams(factory *f, void **out) { (void)f; return rparams_default(out); }
static HRESULT __stdcall fa1_CreateMonitorRenderingParams(factory *f, HANDLE mon, void **out)
{
    (void)f; (void)mon;
    return rparams_default(out);
}
static HRESULT __stdcall fa1_CreateCustomRenderingParams(factory *f, FLOAT gamma, FLOAT contrast, FLOAT ct,
                                                         UINT32 geom, UINT32 mode, void **out)
{
    (void)f;
    return rparams_new(gamma, contrast, 1.0f, ct, geom, mode, 0, out);
}
static HRESULT __stdcall fa1_GetGdiInterop(factory *f, void **out) { (void)f; *out = &gdi_interop; return S_OK; }

static HRESULT __stdcall fa1_CreateGlyphRunAnalysis(factory *f, const DWRITE_GLYPH_RUN *run, FLOAT ppd,
                                                    const DWRITE_MATRIX *m, UINT32 mode, UINT32 measuring, FLOAT bx,
                                                    FLOAT by, void **out)
{
    (void)f; (void)measuring;
    return analysis_new(run, ppd, m, mode, 0, bx, by, out);
}

static HRESULT __stdcall fa2_GetEudcFontCollection(factory *f, void **out, BOOL check)
{
    (void)f; (void)check;
    *out = coll_new();
    return *out ? S_OK : E_OUTOFMEMORY;
}
static HRESULT __stdcall fa2_CreateCustomRenderingParams(factory *f, FLOAT gamma, FLOAT contrast, FLOAT gray, FLOAT ct,
                                                         UINT32 geom, UINT32 mode, void **out)
{
    (void)f;
    return rparams_new(gamma, contrast, gray, ct, geom, mode, 0, out);
}
static HRESULT __stdcall fa3_GetSystemFontFallback(factory *f, void **out) { (void)f; *out = &fallback_obj; return S_OK; }
static HRESULT __stdcall fa3_CreateCustomRenderingParams(factory *f, FLOAT gamma, FLOAT contrast, FLOAT gray, FLOAT ct,
                                                         UINT32 geom, UINT32 mode, UINT32 grid, void **out)
{
    (void)f;
    return rparams_new(gamma, contrast, gray, ct, geom, mode, grid, out);
}
static HRESULT __stdcall fa3_CreateGlyphRunAnalysis(factory *f, const DWRITE_GLYPH_RUN *run, const DWRITE_MATRIX *m,
                                                    UINT32 mode, UINT32 measuring, UINT32 grid, UINT32 aa, FLOAT bx,
                                                    FLOAT by, void **out)
{
    (void)f; (void)measuring; (void)grid;
    return analysis_new(run, 1.0f, m, mode, aa, bx, by, out);
}

static void *factory_vtbl[] = {
    IUNK,
    fa1_GetSystemFontCollection, fa1_CreateCustomFontCollection, fa1_RegisterLoader, fa1_RegisterLoader,
    fa1_CreateFontFileReference, fa1_CreateCustomFontFileReference, fa1_CreateFontFace, fa1_CreateRenderingParams,
    fa1_CreateMonitorRenderingParams, fa1_CreateCustomRenderingParams, fa1_RegisterLoader, fa1_RegisterLoader,
    NI /* CreateTextFormat */, NI /* CreateTypography */, fa1_GetGdiInterop, NI /* CreateTextLayout */,
    NI /* CreateGdiCompatibleTextLayout */, NI /* CreateEllipsisTrimmingSign */, NI /* CreateTextAnalyzer */,
    NI /* CreateNumberSubstitution */, fa1_CreateGlyphRunAnalysis,
    /* IDWriteFactory1 */
    fa2_GetEudcFontCollection, fa2_CreateCustomRenderingParams,
    /* IDWriteFactory2 */
    fa3_GetSystemFontFallback, NI /* CreateFontFallbackBuilder */, NI /* TranslateColorGlyphRun */,
    fa3_CreateCustomRenderingParams, fa3_CreateGlyphRunAnalysis,
};

static HRESULT __stdcall sf_qi(obj *o, REFIID iid, void **out) { return obj_qi(o, iid, out); }
static factory shared_factory;

EXPORT HRESULT __stdcall DWriteCreateFactory(UINT32 type, REFIID iid, void **out)
{
    if (!out) return E_POINTER;
    *out = NULL;
    obj *f;
    if (type == 0) {                                        /* DWRITE_FACTORY_TYPE_SHARED */
        f = &shared_factory.o;
        if (!f->vtbl) {
            f->ref = 1 << 30;                               /* never freed */
            f->iids[0] = &IID_IDWriteFactory;
            f->iids[1] = &IID_IDWriteFactory1;
            f->iids[2] = &IID_IDWriteFactory2;
            __atomic_store_n(&f->vtbl, factory_vtbl, __ATOMIC_RELEASE);
        }
        return sf_qi(f, iid, out);
    }
    f = obj_new(sizeof(factory), factory_vtbl, NULL, &IID_IDWriteFactory, &IID_IDWriteFactory1, &IID_IDWriteFactory2);
    if (!f) return E_OUTOFMEMORY;
    HRESULT hr = obj_qi(f, iid, out);
    obj_release(f);
    return hr;
}
