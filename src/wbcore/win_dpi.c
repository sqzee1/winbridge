/* win_dpi.c - DPI awareness and per-window DPI (phase 7c-4).
 *
 * Scales are in 120ths (120 = 100 %, 180 = 150 %), as the Wayland
 * fractional-scale protocol gives them; a DPI is 96 * scale / 120.
 *
 * The process has one awareness (Windows' DPI_AWARENESS), set once by the
 * exe's manifest, SetProcessDpiAwarenessContext & co:
 *   unaware (0)      everything at 96 DPI; the compositor stretches the
 *                    window on scaled outputs, as Windows stretches bitmaps
 *   system (1)       everything at the system DPI: the primary output's
 *                    scale, latched the first time anyone asks
 *   per monitor (2)  each top-level at its own output's DPI; a change
 *                    sends WM_GETDPISCALEDSIZE (v2) and WM_DPICHANGED
 * The window's "render scale" is the scale its pixels are drawn at. The
 * driver gets it with every present: the wl_buffer holds the window's
 * pixels and a wp_viewport shows them at size * 120 / scale.
 *
 * Screen sizes and DPI-dependent metrics follow the awareness: an unaware
 * process sees the screen in 96-DPI pixels, an aware one in physical
 * pixels with metrics scaled to the system DPI.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "win_private.h"

int dpi_awareness;              /* DPI_AWARENESS: 0 unaware, 1 system, 2 per monitor */
uint32_t dpi_flags;             /* WB_DPIF_* */
static uint32_t system_scale;   /* latched */

static uint32_t scale_dpi(uint32_t scale) { return (96 * scale + 60) / 120; }

static int muldiv(int v, int num, int den)
{
    int64_t p = (int64_t)v * num;
    return (int)(p >= 0 ? (p + den / 2) / den : (p - den / 2) / den);
}

uint32_t primary_scale(void)
{
    wb_screen_info si;
    get_screen(&si);
    if (si.scale120 >= 60) return (uint32_t)si.scale120;
    return si.scale > 0 ? (uint32_t)si.scale * 120 : 120;
}

static uint32_t sys_scale(void)
{
    if (!system_scale) system_scale = primary_scale();
    return system_scale;
}

uint32_t system_dpi(void) { return dpi_awareness ? scale_dpi(sys_scale()) : 96; }

/* the scale a top-level's pixels are drawn at */
uint32_t render_scale(wwin *w)
{
    switch (dpi_awareness) {
    case 0: return 120;
    case 1: return sys_scale();
    default: return w && w->mon_scale ? w->mon_scale : primary_scale();
    }
}

uint32_t window_dpi(wwin *w)
{
    wwin *t = top_of(w);
    return scale_dpi(render_scale(t ? t : w));
}

/* the screen as the process sees it: 96-DPI pixels when unaware */
void get_screen_app(wb_screen_info *si)
{
    get_screen(si);
    uint32_t p = primary_scale(), want = dpi_awareness == 0 ? 120 : dpi_awareness == 1 ? sys_scale() : p;
    if (want != p) {
        si->width = muldiv(si->width, (int)want, (int)p);
        si->height = muldiv(si->height, (int)want, (int)p);
    }
}

/* GetSystemMetrics at 96 DPI; *scalable: the value grows with the DPI */
static LONG metric_96(int index, const wb_screen_info *si, int *scalable)
{
    int sw = si->width, sh = si->height;
    *scalable = 0;
    switch (index) {
    case 0: case 16: case 61: case 78: return sw;                    /* SM_CXSCREEN, CXFULLSCREEN, CXMAXIMIZED, CXVIRTUALSCREEN */
    case 1: case 62: case 79: return sh;                             /* SM_CYSCREEN, CYMAXIMIZED, CYVIRTUALSCREEN */
    case 5: case 6: return 1;                                        /* SM_CXBORDER, SM_CYBORDER */
    case 19: return 1;                                               /* SM_MOUSEPRESENT */
    case 36: case 37: return 4;                                      /* SM_CXDOUBLECLK, SM_CYDOUBLECLK */
    case 43: return 3;                                               /* SM_CMOUSEBUTTONS */
    case 75: return 1;                                               /* SM_MOUSEWHEELPRESENT */
    case 76: case 77: return 0;                                      /* SM_XVIRTUALSCREEN, SM_YVIRTUALSCREEN */
    case 80: return 1;                                               /* SM_CMONITORS */
    case 81: return 1;                                               /* SM_SAMEDISPLAYFORMAT */
    }
    *scalable = 1;
    switch (index) {
    case 2: case 3: case 9: case 10: case 20: case 21: return 17;    /* scroll bars and thumbs */
    case 4: return 23;                                               /* SM_CYCAPTION */
    case 7: case 8: return 3;                                        /* SM_CXDLGFRAME */
    case 11: case 12: case 13: case 14: case 38: case 39: return 32; /* icons, cursors, icon spacing (approx.) */
    case 15: return 20;                                              /* SM_CYMENU */
    case 28: return 136;                                             /* SM_CXMIN */
    case 29: return 39;                                              /* SM_CYMIN */
    case 30: case 31: return 22;                                     /* SM_CXSIZE, SM_CYSIZE */
    case 32: case 33: return 8;                                     /* SM_CXFRAME, SM_CYFRAME (sizing frame + padding) */
    case 34: return 136;                                             /* SM_CXMINTRACK */
    case 35: return 39;                                              /* SM_CYMINTRACK */
    case 49: case 50: return 16;                                     /* SM_CXSMICON, SM_CYSMICON */
    case 92: return 4;                                               /* SM_CXPADDEDBORDER */
    }
    *scalable = 0;
    return 0;
}

LONG system_metric(int index, uint32_t dpi)
{
    wb_screen_info si;
    get_screen_app(&si);
    if (index == 17) return si.height - muldiv(23, (int)dpi, 96);  /* SM_CYFULLSCREEN: minus a caption */
    int scalable;
    LONG v = metric_96(index, &si, &scalable);
    return scalable ? muldiv(v, (int)dpi, 96) : v;
}

/* a top-level's output scale changed (driver, or the headless test hook); lock held */
void dpi_scale_changed(wwin *w, uint32_t scale)
{
    if (!w || scale < 60 || w->mon_scale == scale) return;
    uint32_t old = window_dpi(w);
    w->mon_scale = scale;
    uint32_t dpi = window_dpi(w);
    if (dpi_awareness != 2 || dpi == old) return;
    /* the suggested rect keeps the top-left corner and scales the size */
    int ww = w->wr.right - w->wr.left, wh = w->wr.bottom - w->wr.top;
    w->dpi_size[0] = muldiv(ww, (int)dpi, (int)old);
    w->dpi_size[1] = muldiv(wh, (int)dpi, (int)old);
    if (dpi_flags & WB_DPIF_V2)
        send_notify(w, WM_GETDPISCALEDSIZE, dpi, (uint64_t)(uintptr_t)w->dpi_size);
    w->dpi_rect = (wb_rect){ w->wr.left, w->wr.top, w->wr.left + w->dpi_size[0], w->wr.top + w->dpi_size[1] };
    send_notify(w, WM_DPICHANGED, dpi | dpi << 16, (uint64_t)(uintptr_t)&w->dpi_rect);
}

/* NtUserWbDpi: one entry for the DPI queries (WB_DPI_*) */
NTSTATUS wb_NtUserWbDpi(ULONG Op, ULONG_PTR Arg, PVOID Out)
{
    NTSTATUS st = STATUS_SUCCESS;
    if (Op == WB_DPI_TEST_SCALE) display();             /* settles display_state */
    pthread_mutex_lock(&win_lock);
    switch (Op) {
    case WB_DPI_GET_PROCESS: {
        wb_dpi_info info = { dpi_awareness, dpi_flags, system_dpi() };
        if (Out) memcpy(Out, &info, sizeof info); else st = STATUS_ACCESS_VIOLATION;
        break;
    }
    case WB_DPI_SET_PROCESS: {
        int a = (int)(Arg & 0xFF);
        if (a < 0 || a > 2) { st = STATUS_INVALID_PARAMETER; break; }
        if (dpi_flags & WB_DPIF_SET) { st = STATUS_ACCESS_DENIED; break; }
        dpi_awareness = a;
        dpi_flags = WB_DPIF_SET | ((uint32_t)(Arg >> 8) & (WB_DPIF_V2 | WB_DPIF_GDISCALED));
        break;
    }
    case WB_DPI_WINDOW: {
        wwin *w = get_win(Arg);
        if (!w) { st = STATUS_INVALID_HANDLE; break; }
        if (Out) *(ULONG *)Out = window_dpi(w); else st = STATUS_ACCESS_VIOLATION;
        break;
    }
    case WB_DPI_MONITOR:
        if (!Out) { st = STATUS_ACCESS_VIOLATION; break; }
        *(ULONG *)Out = dpi_awareness == 2 ? scale_dpi(primary_scale()) : system_dpi();
        break;
    case WB_DPI_METRIC:
        if (!Out) { st = STATUS_ACCESS_VIOLATION; break; }
        *(LONG *)Out = system_metric((int)(Arg & 0xFFFF), (uint32_t)(Arg >> 16) ? (uint32_t)(Arg >> 16) : system_dpi());
        break;
    case WB_DPI_TEST_SCALE: {
        /* without a display only: the one (virtual) output gets a new scale */
        uint32_t s = (uint32_t)Arg;
        if (display_state > 0) { st = STATUS_NOT_SUPPORTED; break; }
        if (s < 60 || s > 960) { st = STATUS_INVALID_PARAMETER; break; }
        for (int i = 1; i < win_hi; i++)             /* the old scale first: window_dpi falls back to the primary */
            if (windows[i] && windows[i]->used && !windows[i]->mon_scale) windows[i]->mon_scale = primary_scale();
        screen_default.scale120 = (int32_t)s;
        screen_default.scale = (int32_t)((s + 119) / 120);
        for (int i = 1; i < win_hi; i++) {
            wwin *w = windows[i];
            if (w && w->used && !(w->style & WS_CHILD)) dpi_scale_changed(w, s);
        }
        break;
    }
    default:
        st = STATUS_INVALID_PARAMETER;
    }
    pthread_mutex_unlock(&win_lock);
    return st;
}
