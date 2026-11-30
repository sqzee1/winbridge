/* paint.c - user32: update regions, BeginPaint/EndPaint, window DCs,
 * rectangle filling, DrawText, system colors and rectangle helpers.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "user32.h"

/* ---------------- update region ---------------- */

USER BOOL InvalidateRect(HWND hwnd, const RECT *r, BOOL erase)
{
    NTSTATUS st = NtUserInvalidateRect(hwnd, (PVOID)r, (ULONG)(erase != 0));
    if (!NT_SUCCESS(st)) { set_nt_error(st); return FALSE; }
    return TRUE;
}

USER BOOL InvalidateRgn(HWND hwnd, HRGN rgn, BOOL erase)
{
    (void)rgn;                                       /* bounding-rectangle update regions in 7a */
    return InvalidateRect(hwnd, NULL, erase);
}

USER BOOL ValidateRect(HWND hwnd, const RECT *r)
{
    NTSTATUS st = NtUserValidateRect(hwnd, (PVOID)r);
    if (!NT_SUCCESS(st)) { set_nt_error(st); return FALSE; }
    return TRUE;
}

USER BOOL ValidateRgn(HWND hwnd, HRGN rgn) { (void)rgn; return ValidateRect(hwnd, NULL); }

USER BOOL GetUpdateRect(HWND hwnd, RECT *r, BOOL erase)
{
    ULONG ne = 0;
    RECT tmp;
    NTSTATUS st = NtUserGetUpdateRect(hwnd, r ? r : &tmp, &ne);
    if (!NT_SUCCESS(st)) { set_nt_error(st); return FALSE; }
    if (ne && erase) {
        /* erase now, as Windows does when asked */
        HDC hdc = WbGdiGetDC(hwnd, r ? r : &tmp);
        if (hdc) { SendMessageW(hwnd, WM_ERASEBKGND, (WPARAM)hdc, 0); WbGdiReleaseDC(hdc); }
    }
    return ne != 0;
}

USER int GetUpdateRgn(HWND hwnd, HRGN rgn, BOOL erase)
{
    (void)rgn;
    return GetUpdateRect(hwnd, NULL, erase) ? 2 /* SIMPLEREGION */ : 1 /* NULLREGION */;
}

USER BOOL UpdateWindow(HWND hwnd)
{
    ULONG ne = 0;
    RECT r;
    if (!NT_SUCCESS(NtUserGetUpdateRect(hwnd, &r, &ne))) { set_error(ERROR_INVALID_WINDOW_HANDLE); return FALSE; }
    if (ne && IsWindowVisible(hwnd)) SendMessageW(hwnd, WM_PAINT, 0, 0);
    return TRUE;
}

USER BOOL RedrawWindow(HWND hwnd, const RECT *r, HRGN rgn, UINT flags)
{
    (void)rgn;
    if (flags & RDW_INVALIDATE) InvalidateRect(hwnd, r, (flags & RDW_ERASE) != 0);
    if (flags & RDW_VALIDATE) ValidateRect(hwnd, r);
    if ((flags & (RDW_UPDATENOW | RDW_ERASENOW)) && hwnd) UpdateWindow(hwnd);
    return TRUE;
}

USER HDC BeginPaint(HWND hwnd, PAINTSTRUCT *ps)
{
    if (!ps) return NULL;
    NTSTATUS st = NtUserBeginPaint(hwnd, ps);
    if (!NT_SUCCESS(st)) { set_nt_error(st); return NULL; }
    HDC hdc = WbGdiGetDC(hwnd, &ps->rcPaint);
    ps->hdc = hdc;
    if (hdc && ps->fErase) ps->fErase = !SendMessageW(hwnd, WM_ERASEBKGND, (WPARAM)hdc, 0);
    return hdc;
}

USER BOOL EndPaint(HWND hwnd, const PAINTSTRUCT *ps)
{
    (void)hwnd;
    if (ps && ps->hdc) WbGdiReleaseDC(ps->hdc);
    return TRUE;
}

USER HDC GetDC(HWND hwnd)
{
    if ((uintptr_t)hwnd == WB_HWND_DESKTOP) hwnd = NULL;
    if (hwnd && !win_valid(hwnd)) { set_error(ERROR_INVALID_WINDOW_HANDLE); return NULL; }
    return WbGdiGetDC(hwnd, NULL);
}

USER HDC GetDCEx(HWND hwnd, HRGN clip, DWORD flags) { (void)clip; (void)flags; return GetDC(hwnd); }
USER HDC GetWindowDC(HWND hwnd) { return GetDC(hwnd); }    /* no non-client area in 7a */
USER int ReleaseDC(HWND hwnd, HDC hdc) { (void)hwnd; return WbGdiReleaseDC(hdc); }

USER HWND WindowFromDC(HDC hdc) { return WbGdiDCWindow(hdc); }

/* ---------------- system colors ---------------- */

static const COLORREF sys_colors[COLOR_MAX] = {
    RGB(200, 200, 200), RGB(0, 0, 0),       RGB(153, 180, 209), RGB(191, 205, 219),   /* 0-3 */
    RGB(240, 240, 240), RGB(255, 255, 255), RGB(100, 100, 100), RGB(0, 0, 0),         /* 4-7 */
    RGB(0, 0, 0),       RGB(0, 0, 0),       RGB(180, 180, 180), RGB(244, 247, 252),   /* 8-11 */
    RGB(171, 171, 171), RGB(0, 120, 215),   RGB(255, 255, 255), RGB(240, 240, 240),   /* 12-15 */
    RGB(160, 160, 160), RGB(109, 109, 109), RGB(0, 0, 0),       RGB(0, 0, 0),         /* 16-19 */
    RGB(255, 255, 255), RGB(105, 105, 105), RGB(227, 227, 227), RGB(0, 0, 0),         /* 20-23 */
    RGB(255, 255, 225), RGB(0, 0, 0),       RGB(0, 102, 204),   RGB(185, 209, 234),   /* 24-27 */
    RGB(215, 228, 242), RGB(51, 153, 255),  RGB(240, 240, 240),                       /* 28-30 */
};
static HBRUSH sys_brushes[COLOR_MAX];

USER DWORD GetSysColor(int i) { return i >= 0 && i < COLOR_MAX ? sys_colors[i] : 0; }

USER HBRUSH GetSysColorBrush(int i)
{
    if (i < 0 || i >= COLOR_MAX) return NULL;
    if (!sys_brushes[i]) sys_brushes[i] = CreateSolidBrush(sys_colors[i]);
    return sys_brushes[i];
}

USER BOOL SetSysColors(int n, const INT *which, const COLORREF *values) { (void)n; (void)which; (void)values; return TRUE; }

/* a class/FillRect brush may be COLOR_xxx + 1 */
static HBRUSH real_brush(HBRUSH br)
{
    uintptr_t v = (uintptr_t)br;
    if (v && v <= COLOR_MAX) return GetSysColorBrush((int)v - 1);
    return br;
}

/* ---------------- rectangle drawing ---------------- */

USER int FillRect(HDC hdc, const RECT *r, HBRUSH br)
{
    if (!r || !(br = real_brush(br))) return 0;
    HGDIOBJ old = SelectObject(hdc, br);
    if (!old) return 0;
    PatBlt(hdc, r->left, r->top, r->right - r->left, r->bottom - r->top, PATCOPY);
    SelectObject(hdc, old);
    return 1;
}

USER int FrameRect(HDC hdc, const RECT *r, HBRUSH br)
{
    if (!r || !(br = real_brush(br)) || r->right <= r->left || r->bottom <= r->top) return 0;
    HGDIOBJ old = SelectObject(hdc, br);
    if (!old) return 0;
    LONG w = r->right - r->left, h = r->bottom - r->top;
    PatBlt(hdc, r->left, r->top, w, 1, PATCOPY);
    PatBlt(hdc, r->left, r->bottom - 1, w, 1, PATCOPY);
    PatBlt(hdc, r->left, r->top, 1, h, PATCOPY);
    PatBlt(hdc, r->right - 1, r->top, 1, h, PATCOPY);
    SelectObject(hdc, old);
    return 1;
}

USER BOOL InvertRect(HDC hdc, const RECT *r)
{
    return r && PatBlt(hdc, r->left, r->top, r->right - r->left, r->bottom - r->top, DSTINVERT);
}

USER BOOL DrawFocusRect(HDC hdc, const RECT *r)
{
    if (!r) return FALSE;
    LONG w = r->right - r->left, h = r->bottom - r->top;
    PatBlt(hdc, r->left, r->top, w, 1, DSTINVERT);
    PatBlt(hdc, r->left, r->bottom - 1, w, 1, DSTINVERT);
    PatBlt(hdc, r->left, r->top + 1, 1, h - 2, DSTINVERT);
    PatBlt(hdc, r->right - 1, r->top + 1, 1, h - 2, DSTINVERT);
    return TRUE;
}

/* ---------------- DrawText ---------------- */

typedef struct { int start, len, width; } dt_line;

static int text_width(HDC hdc, const WCHAR *s, int n)
{
    SIZE sz = { 0, 0 };
    if (n > 0) GetTextExtentPoint32W(hdc, s, n, &sz);
    return sz.cx;
}

USER int DrawTextExW(HDC hdc, LPWSTR text, int count, RECT *rc, UINT fmt, void *params);

USER int DrawTextW(HDC hdc, LPCWSTR text, int count, RECT *rc, UINT fmt)
{
    if (!text || !rc) return 0;
    if (count < 0) count = wstrlen(text);

    /* prepared copy: prefix characters removed, tabs expanded */
    TEXTMETRICW tm;
    if (!GetTextMetricsW(hdc, &tm)) { tm.tmHeight = 16; tm.tmAveCharWidth = 7; tm.tmExternalLeading = 0; }
    int cap = count * 8 + 1;
    WCHAR *s = u_malloc((size_t)cap * sizeof(WCHAR));
    if (!s) return 0;
    int n = 0, col = 0;
    for (int i = 0; i < count; i++) {
        WCHAR c = text[i];
        if (c == '&' && !(fmt & DT_NOPREFIX)) {
            if (i + 1 < count && text[i + 1] == '&') { s[n++] = '&'; i++; col++; }
            continue;
        }
        if (c == '\t' && (fmt & DT_EXPANDTABS)) {
            do { s[n++] = ' '; col++; } while (col % 8);
            continue;
        }
        s[n++] = c;
        col = (c == '\n') ? 0 : col + 1;
    }

    /* lines */
    int maxw = rc->right - rc->left, nl = 0, lcap = 16;
    dt_line *lines = u_malloc((size_t)lcap * sizeof *lines);
    if (!lines) { u_free(s); return 0; }
    int pos = 0;
    while (pos <= n) {
        int end = pos;
        if (fmt & DT_SINGLELINE) end = n;
        else while (end < n && s[end] != '\n' && s[end] != '\r') end++;
        int seg = pos;
        do {
            int len = end - seg;
            if ((fmt & DT_WORDBREAK) && !(fmt & DT_SINGLELINE) && len > 0 && text_width(hdc, s + seg, len) > maxw) {
                /* greedy: the longest prefix ending at a space that fits; a lone long word overflows */
                int fit = 0;
                for (int k = 1; k <= len; k++) {
                    if ((k == len || s[seg + k] == ' ') && text_width(hdc, s + seg, k) <= maxw) fit = k;
                    else if (text_width(hdc, s + seg, k) > maxw && fit) break;
                }
                if (!fit) { fit = 1; while (fit < len && s[seg + fit] != ' ') fit++; }
                len = fit;
            }
            if (nl == lcap) {
                dt_line *g = u_malloc((size_t)lcap * 2 * sizeof *g);
                if (!g) break;
                memcpy(g, lines, (size_t)nl * sizeof *g);
                u_free(lines);
                lines = g;
                lcap *= 2;
            }
            lines[nl].start = seg;
            lines[nl].len = len;
            lines[nl].width = text_width(hdc, s + seg, len);
            nl++;
            seg += len;
            while (seg < end && s[seg] == ' ' && (fmt & DT_WORDBREAK)) seg++;
        } while (seg < end);
        if (end >= n) break;
        pos = end + 1;
        if (s[end] == '\r' && pos < n && s[pos] == '\n') pos++;
    }

    int lh = tm.tmHeight, total = nl * lh, widest = 0;
    for (int i = 0; i < nl; i++) if (lines[i].width > widest) widest = lines[i].width;

    if (fmt & DT_CALCRECT) {
        if (!(fmt & DT_WORDBREAK) || widest > maxw || nl <= 1) {
            if (fmt & DT_CENTER) { int cx = (rc->left + rc->right) / 2; rc->left = cx - widest / 2; rc->right = rc->left + widest; }
            else if (fmt & DT_RIGHT) rc->left = rc->right - widest;
            else rc->right = rc->left + widest;
        }
        rc->bottom = rc->top + total;
    } else {
        int y = rc->top;
        if (fmt & DT_SINGLELINE) {
            if (fmt & DT_VCENTER) y = rc->top + ((rc->bottom - rc->top) - lh) / 2;
            else if (fmt & DT_BOTTOM) y = rc->bottom - lh;
        }
        UINT old_align = SetTextAlign(hdc, 0);                 /* TA_LEFT | TA_TOP */
        UINT opts = (fmt & DT_NOCLIP) ? 0 : ETO_CLIPPED;
        for (int i = 0; i < nl; i++, y += lh) {
            int x = rc->left;
            if (fmt & DT_CENTER) x = rc->left + (maxw - lines[i].width) / 2;
            else if (fmt & DT_RIGHT) x = rc->right - lines[i].width;
            if (lines[i].len) ExtTextOutW(hdc, x, y, opts, rc, s + lines[i].start, (UINT)lines[i].len, NULL);
        }
        SetTextAlign(hdc, old_align);
    }
    u_free(lines);
    u_free(s);
    return total ? total : lh;
}

USER int DrawTextExW(HDC hdc, LPWSTR text, int count, RECT *rc, UINT fmt, void *params)
{
    (void)params;
    return DrawTextW(hdc, text, count, rc, fmt);
}

USER int DrawTextA(HDC hdc, LPCSTR text, int count, RECT *rc, UINT fmt)
{
    if (!text) return 0;
    int n = MultiByteToWideChar(0, 0, text, count, NULL, 0);
    WCHAR *w = u_malloc((size_t)(n + 1) * sizeof(WCHAR));
    if (!w) return 0;
    MultiByteToWideChar(0, 0, text, count, w, n);
    if (count < 0 && n > 0) n--;                     /* drop the terminator */
    int r = DrawTextW(hdc, w, n, rc, fmt);
    u_free(w);
    return r;
}

USER int DrawTextExA(HDC hdc, LPSTR text, int count, RECT *rc, UINT fmt, void *params)
{
    (void)params;
    return DrawTextA(hdc, text, count, rc, fmt);
}

/* ---------------- rectangle helpers ---------------- */

USER BOOL SetRect(RECT *r, int l, int t, int ri, int b) { if (!r) return FALSE; r->left = l; r->top = t; r->right = ri; r->bottom = b; return TRUE; }
USER BOOL SetRectEmpty(RECT *r) { return SetRect(r, 0, 0, 0, 0); }
USER BOOL CopyRect(RECT *d, const RECT *s) { if (!d || !s) return FALSE; *d = *s; return TRUE; }
USER BOOL IsRectEmpty(const RECT *r) { return !r || r->left >= r->right || r->top >= r->bottom; }
USER BOOL EqualRect(const RECT *a, const RECT *b)
{
    return a && b && a->left == b->left && a->top == b->top && a->right == b->right && a->bottom == b->bottom;
}
USER BOOL InflateRect(RECT *r, int dx, int dy) { if (!r) return FALSE; r->left -= dx; r->top -= dy; r->right += dx; r->bottom += dy; return TRUE; }
USER BOOL OffsetRect(RECT *r, int dx, int dy) { if (!r) return FALSE; r->left += dx; r->top += dy; r->right += dx; r->bottom += dy; return TRUE; }
USER BOOL PtInRect(const RECT *r, POINT p) { return r && p.x >= r->left && p.x < r->right && p.y >= r->top && p.y < r->bottom; }

USER BOOL IntersectRect(RECT *d, const RECT *a, const RECT *b)
{
    if (!d || !a || !b) return FALSE;
    RECT r = { a->left > b->left ? a->left : b->left, a->top > b->top ? a->top : b->top,
               a->right < b->right ? a->right : b->right, a->bottom < b->bottom ? a->bottom : b->bottom };
    if (IsRectEmpty(&r)) { SetRectEmpty(d); return FALSE; }
    *d = r;
    return TRUE;
}

USER BOOL UnionRect(RECT *d, const RECT *a, const RECT *b)
{
    if (!d || !a || !b) return FALSE;
    if (IsRectEmpty(a)) { if (IsRectEmpty(b)) { SetRectEmpty(d); return FALSE; } *d = *b; return TRUE; }
    if (IsRectEmpty(b)) { *d = *a; return TRUE; }
    RECT r = { a->left < b->left ? a->left : b->left, a->top < b->top ? a->top : b->top,
               a->right > b->right ? a->right : b->right, a->bottom > b->bottom ? a->bottom : b->bottom };
    *d = r;
    return TRUE;
}

USER BOOL SubtractRect(RECT *d, const RECT *a, const RECT *b)
{
    if (!d || !a || !b) return FALSE;
    RECT i;
    *d = *a;
    if (IsRectEmpty(a)) { SetRectEmpty(d); return FALSE; }
    if (!IntersectRect(&i, a, b)) return TRUE;
    /* only a full-width or full-height cut keeps a rectangle */
    if (i.left == a->left && i.right == a->right) {
        if (i.top == a->top) d->top = i.bottom;
        else if (i.bottom == a->bottom) d->bottom = i.top;
    } else if (i.top == a->top && i.bottom == a->bottom) {
        if (i.left == a->left) d->left = i.right;
        else if (i.right == a->right) d->right = i.left;
    }
    if (IsRectEmpty(d)) { SetRectEmpty(d); return FALSE; }
    return TRUE;
}
