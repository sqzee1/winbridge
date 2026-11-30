/* rgnops.h - rectangle-list regions, shared by the host window manager
 * (visible regions of windows) and gdi32 (HRGN, clip regions).
 *
 * A region is an array of non-overlapping rectangles in y-x bands: sorted
 * by top, then left; rectangles of one band share top and bottom. Every
 * operation goes band by band over the union of the y edges of both
 * operands, combines the x intervals and merges a band into the previous
 * one when their intervals are equal, so results stay small and canonical.
 *
 * Header-only and freestanding (no libc): the PE side includes it too.
 * Scratch space comes from the caller (PE code has no ___chkstk_ms, so no
 * big stack frames): WBR_SCRATCH(na, nb) int32_t's.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef WB_RGNOPS_H
#define WB_RGNOPS_H

#include <stdint.h>
#include "wb/guiinfo.h"

enum { WBR_AND = 1, WBR_OR = 2, WBR_XOR = 3, WBR_DIFF = 4 };   /* the RGN_* values */

#define WBR_SCRATCH(na, nb) (10 * ((na) + (nb)) + 4)

static inline void wbr_isort(int32_t *v, int n)
{
    for (int i = 1; i < n; i++) {
        int32_t x = v[i];
        int j = i;
        for (; j > 0 && v[j - 1] > x; j--) v[j] = v[j - 1];
        v[j] = x;
    }
}

/* x intervals of rects covering [y0, y1), merged; out holds pairs; returns pair count */
static inline int wbr_band(const wb_rect *r, int n, int32_t y0, int32_t y1, int32_t *out)
{
    int k = 0;
    for (int i = 0; i < n; i++) {
        if (r[i].top > y0 || r[i].bottom < y1 || r[i].left >= r[i].right) continue;
        /* insert by left */
        int j = k;
        for (; j > 0 && out[2 * (j - 1)] > r[i].left; j--) { out[2 * j] = out[2 * j - 2]; out[2 * j + 1] = out[2 * j - 1]; }
        out[2 * j] = r[i].left;
        out[2 * j + 1] = r[i].right;
        k++;
    }
    int m = 0;                                     /* merge touching/overlapping */
    for (int i = 0; i < k; i++) {
        if (m && out[2 * i] <= out[2 * m - 1]) { if (out[2 * i + 1] > out[2 * m - 1]) out[2 * m - 1] = out[2 * i + 1]; }
        else { out[2 * m] = out[2 * i]; out[2 * m + 1] = out[2 * i + 1]; m++; }
    }
    return m;
}

/* result = a op b; returns the rectangle count, -1 when it would exceed cap.
 * out may not alias a or b; scratch: WBR_SCRATCH(na, nb) int32_t's. */
static inline int wbr_op(const wb_rect *a, int na, const wb_rect *b, int nb, int op, wb_rect *out, int cap,
                         int32_t *scratch)
{
    int32_t *ys = scratch, *ia = ys + 2 * (na + nb), *ib = ia + 2 * na + 2, *ic = ib + 2 * nb + 2;
    int ny = 0;
    for (int i = 0; i < na; i++) { ys[ny++] = a[i].top; ys[ny++] = a[i].bottom; }
    for (int i = 0; i < nb; i++) { ys[ny++] = b[i].top; ys[ny++] = b[i].bottom; }
    wbr_isort(ys, ny);
    int u = 0;
    for (int i = 0; i < ny; i++) if (!u || ys[i] != ys[u - 1]) ys[u++] = ys[i];

    int n = 0, prev_start = -1, prev_count = 0;
    for (int yi = 0; yi + 1 < u; yi++) {
        int32_t y0 = ys[yi], y1 = ys[yi + 1];
        int ka = wbr_band(a, na, y0, y1, ia), kb = wbr_band(b, nb, y0, y1, ib);
        /* sweep the x edges of both interval lists */
        int pa = 0, pb = 0, kc = 0, in_a = 0, in_b = 0, inside = 0;
        int32_t start = 0;
        while (pa < 2 * ka || pb < 2 * kb) {
            int32_t xa = pa < 2 * ka ? ia[pa] : INT32_MAX, xb = pb < 2 * kb ? ib[pb] : INT32_MAX;
            int32_t x = xa < xb ? xa : xb;
            if (xa == x) { in_a = !(pa & 1); pa++; }
            if (xb == x) { in_b = !(pb & 1); pb++; }
            int now = op == WBR_AND ? (in_a && in_b) : op == WBR_OR ? (in_a || in_b) :
                      op == WBR_XOR ? (in_a != in_b) : (in_a && !in_b);
            if (now && !inside) start = x;
            else if (!now && inside && x > start) { ic[2 * kc] = start; ic[2 * kc + 1] = x; kc++; }
            inside = now;
        }
        if (!kc) { prev_start = -1; continue; }
        /* same intervals as the band right above: extend it */
        if (prev_start >= 0 && prev_count == kc && out[prev_start].bottom == y0) {
            int same = 1;
            for (int i = 0; i < kc && same; i++)
                same = out[prev_start + i].left == ic[2 * i] && out[prev_start + i].right == ic[2 * i + 1];
            if (same) { for (int i = 0; i < kc; i++) out[prev_start + i].bottom = y1; continue; }
        }
        if (n + kc > cap) return -1;
        prev_start = n;
        prev_count = kc;
        for (int i = 0; i < kc; i++) out[n++] = (wb_rect){ ic[2 * i], y0, ic[2 * i + 1], y1 };
    }
    return n;
}

/* bounding box; empty region: all zero */
static inline wb_rect wbr_box(const wb_rect *r, int n)
{
    wb_rect b = { 0, 0, 0, 0 };
    for (int i = 0; i < n; i++) {
        if (r[i].left >= r[i].right || r[i].top >= r[i].bottom) continue;
        if (b.left >= b.right) { b = r[i]; continue; }
        if (r[i].left < b.left) b.left = r[i].left;
        if (r[i].top < b.top) b.top = r[i].top;
        if (r[i].right > b.right) b.right = r[i].right;
        if (r[i].bottom > b.bottom) b.bottom = r[i].bottom;
    }
    return b;
}

static inline int wbr_contains(const wb_rect *r, int n, int32_t x, int32_t y)
{
    for (int i = 0; i < n; i++)
        if (x >= r[i].left && x < r[i].right && y >= r[i].top && y < r[i].bottom) return 1;
    return 0;
}

#endif
