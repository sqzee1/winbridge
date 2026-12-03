/* emf.c - the gdi32 functions Chromium delay-loads (phase 10): enhanced
 * metafiles (printing and the clipboard), color profiles and a few DC
 * attributes. No metafile recording yet: creation fails, so callers take
 * their no-metafile path.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "gdi.h"

GDI HDC CreateEnhMetaFileW(HDC ref, LPCWSTR file, const RECT *r, LPCWSTR desc)
{
    (void)ref; (void)file; (void)r; (void)desc;
    return NULL;
}
GDI HANDLE CloseEnhMetaFile(HDC hdc) { (void)hdc; return NULL; }
GDI BOOL DeleteEnhMetaFile(HANDLE emf) { (void)emf; return emf != NULL; }
GDI BOOL EnumEnhMetaFile(HDC hdc, HANDLE emf, void *proc, void *data, const RECT *r)
{
    (void)hdc; (void)emf; (void)proc; (void)data; (void)r;
    return FALSE;
}
GDI UINT GetEnhMetaFileBits(HANDLE emf, UINT size, BYTE *buf) { (void)emf; (void)size; (void)buf; return 0; }
GDI UINT GetEnhMetaFileHeader(HANDLE emf, UINT size, void *hdr) { (void)emf; (void)size; (void)hdr; return 0; }
GDI BOOL PlayEnhMetaFile(HDC hdc, HANDLE emf, const RECT *r) { (void)hdc; (void)emf; (void)r; return FALSE; }
GDI BOOL PlayEnhMetaFileRecord(HDC hdc, void *table, const void *rec, UINT n)
{
    (void)hdc; (void)table; (void)rec; (void)n;
    return FALSE;
}
GDI HANDLE SetEnhMetaFileBits(UINT size, const BYTE *data) { (void)size; (void)data; return NULL; }
GDI BOOL GdiComment(HDC hdc, UINT size, const BYTE *data) { (void)hdc; (void)size; (void)data; return TRUE; }
GDI BOOL CancelDC(HDC hdc) { (void)hdc; return TRUE; }

/* no color management: the display is treated as sRGB */
GDI BOOL GetICMProfileW(HDC hdc, DWORD *size, LPWSTR name)
{
    (void)hdc; (void)size; (void)name;
    return FALSE;
}

GDI int SetArcDirection(HDC hdc, int dir) { (void)hdc; (void)dir; return 1; /* AD_COUNTERCLOCKWISE */ }
GDI BOOL SetMiterLimit(HDC hdc, float limit, float *old) { (void)hdc; (void)limit; if (old) *old = 10.0f; return TRUE; }
GDI BOOL SetBrushOrgEx(HDC hdc, int x, int y, POINT *old)
{
    (void)hdc; (void)x; (void)y;
    if (old) { old->x = 0; old->y = 0; }
    return TRUE;
}

/* no per-pixel blending yet: an opaque stretch of the source */
BOOL StretchBlt(HDC dst, int x, int y, int w, int h, HDC src, int sx, int sy, int sw, int sh, DWORD rop);
GDI BOOL GdiAlphaBlend(HDC dst, int x, int y, int w, int h, HDC src, int sx, int sy, int sw, int sh, DWORD blend)
{
    (void)blend;
    return StretchBlt(dst, x, y, w, h, src, sx, sy, sw, sh, 0x00CC0020 /* SRCCOPY */);
}
