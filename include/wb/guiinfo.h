/* guiinfo.h - structures shared by the host window manager (src/wbcore/window.c),
 * its GUI driver (src/gui) and the PE user32/gdi32. Plain C, stdint only.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef WB_GUIINFO_H
#define WB_GUIINFO_H

#include <stdint.h>

typedef struct { int32_t left, top, right, bottom; } wb_rect;
typedef struct { int32_t x, y; } wb_point;

/* MSG, x64 layout */
typedef struct {
    uint64_t hwnd;
    uint32_t message;
    uint32_t pad;
    uint64_t wparam;
    uint64_t lparam;
    uint32_t time;
    wb_point pt;
    uint32_t private_;
} wb_msg;
_Static_assert(sizeof(wb_msg) == 48, "MSG");

/* The pixels of a top-level window (client area), owned by the host.
 * The pointer stays valid for the window's lifetime; bits/width/height
 * change on resize (the previous bits stay mapped one more resize, so a DC
 * caught in the middle of a draw does not fault). gdi32 adds what it
 * draws to `dirty`; the host presents dirty pixels on flush and before
 * each GetMessage/PeekMessage of the owning thread. */
typedef struct {
    uint32_t *bits;            /* BGRX, top-down */
    int32_t   width, height;
    int32_t   stride;          /* in pixels */
    wb_rect   dirty;           /* surface coordinates; empty = left >= right */
    uint32_t  generation;      /* bumped on resize */
} wb_surface;

/* NtUserGetSurface: where a window draws */
typedef struct {
    wb_surface *surface;       /* NULL: window has no pixels (not shown yet, or no GUI) */
    int32_t     org_x, org_y;  /* client origin in surface coordinates */
    wb_rect     clip;          /* client area in surface coordinates */
} wb_surface_info;

/* gdi32 text requests (host -> winbridge-gui.so) */
typedef struct {
    int  height;               /* LOGFONT lfHeight: < 0 em height, > 0 cell height, 0 default */
    int  weight;               /* 400 normal, 700 bold */
    int  italic;
    int  fixed;                /* prefer a monospace face */
    char face[64];             /* UTF-8 family name, "" = default */
} wb_font_req;

typedef struct {
    int  ascent, descent, height, internal_leading;
    int  ave_char_width, max_char_width;
    int  weight, italic, pitch_fixed;
    char face[64];
} wb_font_metrics;

/* NtUserGetMessage flags / kinds */
#define WB_GM_REMOVE   0x0001   /* PM_REMOVE */
#define WB_GM_WAIT     0x0100   /* block until a message (GetMessage) */
#define WB_MSG_POSTED  0
#define WB_MSG_SENT    1        /* call the window procedure, then NtUserReplyMessage */

/* NtUserSendMessage flags / kinds */
#define WB_SM_NOTIFY   0x1      /* SendNotifyMessage: do not wait */
#define WB_SM_CONTINUE 0x2      /* keep waiting for the reply of the pending send */
#define WB_SEND_DONE   0        /* *Result holds the reply */
#define WB_SEND_INCOMING 1      /* *Incoming is a message sent to us meanwhile: dispatch, reply, continue */
#define WB_SEND_LOCAL  2        /* the window belongs to this thread: call it directly */

/* NtUserGetWindowRect */
#define WB_RECT_WINDOW 0        /* screen coordinates */
#define WB_RECT_CLIENT 1        /* client coordinates (left = top = 0) */

/* NtUserGetThreadState / NtUserSetThreadState */
#define WB_TS_FOCUS      1
#define WB_TS_ACTIVE     2
#define WB_TS_FOREGROUND 3
#define WB_TS_CAPTURE    4
#define WB_TS_CURSORPOS  5      /* get: wb_point */
#define WB_TS_QUEUE_EVENT 6     /* get: HANDLE of the thread's queue event (MsgWaitForMultipleObjects) */
#define WB_TS_QUEUE_STATUS 7    /* get: uint32_t, HIWORD-less QS_* bits */
#define WB_TS_DESKTOP    8      /* get: HWND */
#define WB_TS_NEXT_TIMER 9      /* get: uint64_t ms until the next timer of this thread, ~0 = none */

/* window handles: the desktop and the first window */
#define WB_HWND_DESKTOP  0x10010u

#endif
