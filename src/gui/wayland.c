/* wayland.c - the Wayland side of winbridge-gui.so.
 *
 * One connection per process, one event thread that dispatches the default
 * queue and turns pointer/keyboard/configure events into host callbacks.
 * Every top-level Windows window is an xdg_toplevel whose content is the
 * client area; frames come from the compositor (xdg-decoration, when it
 * offers server-side decorations) or are absent (tiling compositors).
 *
 * Frames: the host keeps the window's pixels; present() copies them into a
 * free wl_shm buffer (pool of up to 4 per window, reused once the
 * compositor releases them), damages the dirty rectangle and commits.
 *
 * Keyboard: xkbcommon keymap from the compositor; evdev codes map to
 * Windows virtual keys and set-1 scancodes; repeat runs on a timerfd in the
 * event thread with the compositor's rate and delay.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define _GNU_SOURCE
#include "gui.h"
#include "xdg-shell-client-protocol.h"
#include "xdg-decoration-unstable-v1-client-protocol.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/timerfd.h>
#include <unistd.h>
#include <wayland-client.h>
#include <wayland-cursor.h>
#include <xkbcommon/xkbcommon.h>

int wb_text_metrics(const wb_font_req *req, wb_font_metrics *out);
int wb_text_extent(const wb_font_req *req, const uint32_t *text, int n, int *adv);
int wb_text_render(const wb_font_req *req, const uint32_t *text, int n, uint8_t *bm, int w, int h);

#define MAX_BUFFERS 4

typedef struct {
    struct wl_buffer *buf;
    uint32_t *pixels;
    size_t    size;
    int       w, h;
    int       busy;           /* attached, not released yet */
} shm_buffer;

typedef struct surf {
    uint32_t win;
    struct wl_surface *surface;
    struct xdg_surface *xdg;
    struct xdg_toplevel *top;
    struct zxdg_toplevel_decoration_v1 *deco;
    shm_buffer bufs[MAX_BUFFERS];
    int configured;           /* first xdg_surface.configure seen */
    int mapped;               /* a buffer was attached */
    int visible;
    int pending_w, pending_h, activated;
} surf;

static const wb_gui_host *host;
static struct wl_display *display;
static struct wl_registry *registry;
static struct wl_compositor *compositor;
static struct wl_shm *shm;
static struct xdg_wm_base *wm_base;
static struct wl_seat *seat;
static struct wl_pointer *pointer;
static struct wl_keyboard *keyboard;
static struct wl_output *output;
static struct zxdg_decoration_manager_v1 *deco_mgr;
static struct wl_cursor_theme *cursor_theme;
static struct wl_surface *cursor_surface;
static int screen_w = 1920, screen_h = 1080;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;   /* surfaces and buffers */
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;

/* ---------------- buffers ---------------- */

static void buffer_release(void *data, struct wl_buffer *b)
{
    (void)b;
    shm_buffer *sb = data;
    pthread_mutex_lock(&lock);
    sb->busy = 0;
    pthread_cond_broadcast(&cond);
    pthread_mutex_unlock(&lock);
}
static const struct wl_buffer_listener buffer_listener = { buffer_release };

static void buffer_free(shm_buffer *b)
{
    if (b->buf) wl_buffer_destroy(b->buf);
    if (b->pixels) munmap(b->pixels, b->size);
    memset(b, 0, sizeof *b);
}

static int buffer_alloc(shm_buffer *b, int w, int h)
{
    size_t size = (size_t)w * h * 4;
    int fd = memfd_create("wb-shm", MFD_CLOEXEC);
    if (fd < 0) return -1;
    if (ftruncate(fd, (off_t)size) < 0) { close(fd); return -1; }
    void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) { close(fd); return -1; }
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, (int32_t)size);
    b->buf = wl_shm_pool_create_buffer(pool, 0, w, h, w * 4, WL_SHM_FORMAT_XRGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    b->pixels = p;
    b->size = size;
    b->w = w;
    b->h = h;
    b->busy = 0;
    wl_buffer_add_listener(b->buf, &buffer_listener, b);
    return 0;
}

/* a free buffer of the right size; lock held */
static shm_buffer *get_buffer(surf *s, int w, int h)
{
    for (int tries = 0; tries < 50; tries++) {
        for (int i = 0; i < MAX_BUFFERS; i++) {
            shm_buffer *b = &s->bufs[i];
            if (b->buf && !b->busy && (b->w != w || b->h != h)) buffer_free(b);
            if (b->buf && !b->busy) return b;
        }
        for (int i = 0; i < MAX_BUFFERS; i++)
            if (!s->bufs[i].buf) return buffer_alloc(&s->bufs[i], w, h) == 0 ? &s->bufs[i] : NULL;
        struct timespec ts;                 /* all held by the compositor: wait a bit */
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 4 * 1000 * 1000;
        if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
        pthread_cond_timedwait(&cond, &lock, &ts);
    }
    return NULL;
}

/* ---------------- xdg shell ---------------- */

static void wm_ping(void *d, struct xdg_wm_base *b, uint32_t serial) { (void)d; xdg_wm_base_pong(b, serial); }
static const struct xdg_wm_base_listener wm_listener = { wm_ping };

static void xdg_configure(void *data, struct xdg_surface *x, uint32_t serial)
{
    surf *s = data;
    xdg_surface_ack_configure(x, serial);
    pthread_mutex_lock(&lock);
    int first = !s->configured;
    s->configured = 1;
    int w = s->pending_w, h = s->pending_h, act = s->activated;
    pthread_cond_broadcast(&cond);
    pthread_mutex_unlock(&lock);
    if (!first || w || h) host->configure(s->win, w, h, act);
}

static void top_configure(void *data, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *states)
{
    (void)t;
    surf *s = data;
    int act = 0;
    uint32_t *st;
    wl_array_for_each(st, states) if (*st == XDG_TOPLEVEL_STATE_ACTIVATED) act = 1;
    pthread_mutex_lock(&lock);
    s->pending_w = w;
    s->pending_h = h;
    s->activated = act;
    pthread_mutex_unlock(&lock);
}

static void top_close(void *data, struct xdg_toplevel *t) { (void)t; host->close(((surf *)data)->win); }
static void top_bounds(void *d, struct xdg_toplevel *t, int32_t w, int32_t h) { (void)d; (void)t; (void)w; (void)h; }
static void top_caps(void *d, struct xdg_toplevel *t, struct wl_array *c) { (void)d; (void)t; (void)c; }
static const struct xdg_toplevel_listener top_listener = { top_configure, top_close, top_bounds, top_caps };
static const struct xdg_surface_listener xdg_listener = { xdg_configure };

/* ---------------- pointer ---------------- */

static surf *ptr_focus;
static int ptr_x, ptr_y;

static uint32_t win_of(struct wl_surface *s)
{
    surf *p = s ? wl_surface_get_user_data(s) : NULL;
    return p ? p->win : 0;
}

static void p_enter(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s, wl_fixed_t x, wl_fixed_t y)
{
    (void)d;
    ptr_focus = s ? wl_surface_get_user_data(s) : NULL;
    ptr_x = wl_fixed_to_int(x);
    ptr_y = wl_fixed_to_int(y);
    if (cursor_theme && cursor_surface) {
        struct wl_cursor *c = wl_cursor_theme_get_cursor(cursor_theme, "left_ptr");
        if (!c) c = wl_cursor_theme_get_cursor(cursor_theme, "default");
        if (c && c->image_count) {
            struct wl_cursor_image *img = c->images[0];
            wl_pointer_set_cursor(p, serial, cursor_surface, (int32_t)img->hotspot_x, (int32_t)img->hotspot_y);
            wl_surface_attach(cursor_surface, wl_cursor_image_get_buffer(img), 0, 0);
            wl_surface_damage(cursor_surface, 0, 0, (int32_t)img->width, (int32_t)img->height);
            wl_surface_commit(cursor_surface);
        }
    }
    if (ptr_focus) host->pointer(ptr_focus->win, WB_PTR_ENTER, ptr_x, ptr_y, 0, 0, 0, 0);
}

static void p_leave(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s)
{
    (void)d; (void)p; (void)serial;
    uint32_t w = win_of(s);
    if (w) host->pointer(w, WB_PTR_LEAVE, ptr_x, ptr_y, 0, 0, 0, 0);
    ptr_focus = NULL;
}

static void p_motion(void *d, struct wl_pointer *p, uint32_t time, wl_fixed_t x, wl_fixed_t y)
{
    (void)d; (void)p;
    ptr_x = wl_fixed_to_int(x);
    ptr_y = wl_fixed_to_int(y);
    if (ptr_focus) host->pointer(ptr_focus->win, WB_PTR_MOTION, ptr_x, ptr_y, 0, 0, 0, time);
}

static void p_button(void *d, struct wl_pointer *p, uint32_t serial, uint32_t time, uint32_t button, uint32_t state)
{
    (void)d; (void)p; (void)serial;
    int b = button == 0x110 ? WB_BTN_LEFT : button == 0x111 ? WB_BTN_RIGHT : button == 0x112 ? WB_BTN_MIDDLE : 0;
    if (b && ptr_focus) host->pointer(ptr_focus->win, WB_PTR_BUTTON, ptr_x, ptr_y, b, state == WL_POINTER_BUTTON_STATE_PRESSED, 0, time);
}

static void p_axis(void *d, struct wl_pointer *p, uint32_t time, uint32_t axis, wl_fixed_t value)
{
    (void)d; (void)p;
    if (axis != WL_POINTER_AXIS_VERTICAL_SCROLL || !ptr_focus) return;
    /* 10 units per notch on most compositors; WHEEL_DELTA = 120 per notch, positive = up */
    int wheel = (int)(-wl_fixed_to_double(value) * 12.0);
    if (wheel) host->pointer(ptr_focus->win, WB_PTR_WHEEL, ptr_x, ptr_y, 0, 0, wheel, time);
}

static void p_frame(void *d, struct wl_pointer *p) { (void)d; (void)p; }
static void p_axis_source(void *d, struct wl_pointer *p, uint32_t s) { (void)d; (void)p; (void)s; }
static void p_axis_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t a) { (void)d; (void)p; (void)t; (void)a; }
static void p_axis_discrete(void *d, struct wl_pointer *p, uint32_t a, int32_t v) { (void)d; (void)p; (void)a; (void)v; }
static const struct wl_pointer_listener pointer_listener = {
    p_enter, p_leave, p_motion, p_button, p_axis, p_frame, p_axis_source, p_axis_stop, p_axis_discrete,
};

/* ---------------- keyboard ---------------- */

static struct xkb_context *xkb_ctx;
static struct xkb_keymap *keymap;
static struct xkb_state *xkb_st;
static surf *kb_focus;
static int repeat_rate = 25, repeat_delay = 600;
static int repeat_fd = -1;
static uint32_t repeat_key, repeat_time;

/* evdev code -> Windows virtual key (US layout positions; letters/digits by position) */
static const uint8_t evdev_vk[128] = {
    [1] = 0x1B, [2] = '1', [3] = '2', [4] = '3', [5] = '4', [6] = '5', [7] = '6', [8] = '7', [9] = '8', [10] = '9',
    [11] = '0', [12] = 0xBD, [13] = 0xBB, [14] = 0x08, [15] = 0x09,
    [16] = 'Q', [17] = 'W', [18] = 'E', [19] = 'R', [20] = 'T', [21] = 'Y', [22] = 'U', [23] = 'I', [24] = 'O', [25] = 'P',
    [26] = 0xDB, [27] = 0xDD, [28] = 0x0D, [29] = 0x11,
    [30] = 'A', [31] = 'S', [32] = 'D', [33] = 'F', [34] = 'G', [35] = 'H', [36] = 'J', [37] = 'K', [38] = 'L',
    [39] = 0xBA, [40] = 0xDE, [41] = 0xC0, [42] = 0x10, [43] = 0xDC,
    [44] = 'Z', [45] = 'X', [46] = 'C', [47] = 'V', [48] = 'B', [49] = 'N', [50] = 'M',
    [51] = 0xBC, [52] = 0xBE, [53] = 0xBF, [54] = 0x10, [55] = 0x6A, [56] = 0x12, [57] = 0x20, [58] = 0x14,
    [59] = 0x70, [60] = 0x71, [61] = 0x72, [62] = 0x73, [63] = 0x74, [64] = 0x75, [65] = 0x76, [66] = 0x77,
    [67] = 0x78, [68] = 0x79, [69] = 0x90, [70] = 0x91,
    [71] = 0x67, [72] = 0x68, [73] = 0x69, [74] = 0x6D, [75] = 0x64, [76] = 0x65, [77] = 0x66, [78] = 0x6B,
    [79] = 0x61, [80] = 0x62, [81] = 0x63, [82] = 0x60, [83] = 0x6E, [86] = 0xE2, [87] = 0x7A, [88] = 0x7B,
    [96] = 0x0D, [97] = 0x11, [98] = 0x6F, [99] = 0x2C, [100] = 0x12, [102] = 0x24, [103] = 0x26, [104] = 0x21,
    [105] = 0x25, [106] = 0x27, [107] = 0x23, [108] = 0x28, [109] = 0x22, [110] = 0x2D, [111] = 0x2E,
    [119] = 0x13, [125] = 0x5B, [126] = 0x5C, [127] = 0x5D,
};

/* evdev code -> set-1 scancode; evdev codes 1..88 are the set-1 codes */
static uint32_t evdev_scan(uint32_t k)
{
    switch (k) {
    case 96:  return 0x11C; case 97:  return 0x11D; case 98:  return 0x135; case 99:  return 0x137;
    case 100: return 0x138; case 102: return 0x147; case 103: return 0x148; case 104: return 0x149;
    case 105: return 0x14B; case 106: return 0x14D; case 107: return 0x14F; case 108: return 0x150;
    case 109: return 0x151; case 110: return 0x152; case 111: return 0x153; case 119: return 0x45;
    case 125: return 0x15B; case 126: return 0x15C; case 127: return 0x15D;
    default:  return k < 89 ? k : 0;
    }
}

static void emit_key(uint32_t key, int pressed, int repeat, uint32_t time)
{
    if (!kb_focus || key >= 128 || !evdev_vk[key]) return;
    uint32_t ch = 0;
    if (pressed && xkb_st) ch = xkb_state_key_get_utf32(xkb_st, key + 8);
    host->key(kb_focus->win, evdev_vk[key], evdev_scan(key), pressed, repeat, ch, time);
}

static void arm_repeat(uint32_t key, uint32_t time)
{
    if (repeat_fd < 0 || repeat_rate <= 0) return;
    if (keymap && !xkb_keymap_key_repeats(keymap, key + 8)) return;
    repeat_key = key;
    repeat_time = time;
    struct itimerspec it = { { 0, 1000000000L / repeat_rate }, { repeat_delay / 1000, (repeat_delay % 1000) * 1000000L } };
    timerfd_settime(repeat_fd, 0, &it, NULL);
}

static void stop_repeat(void)
{
    struct itimerspec it = { { 0, 0 }, { 0, 0 } };
    if (repeat_fd >= 0) timerfd_settime(repeat_fd, 0, &it, NULL);
    repeat_key = 0;
}

static void k_keymap(void *d, struct wl_keyboard *k, uint32_t format, int32_t fd, uint32_t size)
{
    (void)d; (void)k;
    if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) { close(fd); return; }
    char *map = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (map == MAP_FAILED) return;
    struct xkb_keymap *km = xkb_keymap_new_from_string(xkb_ctx, map, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
    munmap(map, size);
    if (!km) return;
    if (xkb_st) xkb_state_unref(xkb_st);
    if (keymap) xkb_keymap_unref(keymap);
    keymap = km;
    xkb_st = xkb_state_new(km);
}

static void k_enter(void *d, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s, struct wl_array *keys)
{
    (void)d; (void)k; (void)serial; (void)keys;
    kb_focus = s ? wl_surface_get_user_data(s) : NULL;
    if (kb_focus) host->focus(kb_focus->win, 1);
}

static void k_leave(void *d, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s)
{
    (void)d; (void)k; (void)serial;
    stop_repeat();
    uint32_t w = win_of(s);
    if (w) host->focus(w, 0);
    kb_focus = NULL;
}

static void k_key(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t time, uint32_t key, uint32_t state)
{
    (void)d; (void)k; (void)serial;
    int pressed = state == WL_KEYBOARD_KEY_STATE_PRESSED;
    emit_key(key, pressed, 0, time);
    if (pressed) arm_repeat(key, time);
    else if (key == repeat_key) stop_repeat();
}

static void k_mods(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t dep, uint32_t lat, uint32_t lock_, uint32_t group)
{
    (void)d; (void)k; (void)serial;
    if (xkb_st) xkb_state_update_mask(xkb_st, dep, lat, lock_, 0, 0, group);
}

static void k_repeat(void *d, struct wl_keyboard *k, int32_t rate, int32_t delay)
{
    (void)d; (void)k;
    repeat_rate = rate;
    repeat_delay = delay;
}

static const struct wl_keyboard_listener keyboard_listener = { k_keymap, k_enter, k_leave, k_key, k_mods, k_repeat };

/* ---------------- seat / output / registry ---------------- */

static void seat_caps(void *d, struct wl_seat *s, uint32_t caps)
{
    (void)d;
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !pointer) {
        pointer = wl_seat_get_pointer(s);
        wl_pointer_add_listener(pointer, &pointer_listener, NULL);
    }
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !keyboard) {
        keyboard = wl_seat_get_keyboard(s);
        wl_keyboard_add_listener(keyboard, &keyboard_listener, NULL);
    }
}
static void seat_name(void *d, struct wl_seat *s, const char *n) { (void)d; (void)s; (void)n; }
static const struct wl_seat_listener seat_listener = { seat_caps, seat_name };

static void out_geometry(void *d, struct wl_output *o, int32_t x, int32_t y, int32_t pw, int32_t ph, int32_t sub,
                         const char *make, const char *model, int32_t tr)
{ (void)d; (void)o; (void)x; (void)y; (void)pw; (void)ph; (void)sub; (void)make; (void)model; (void)tr; }
static void out_mode(void *d, struct wl_output *o, uint32_t flags, int32_t w, int32_t h, int32_t r)
{
    (void)d; (void)o; (void)r;
    if (flags & WL_OUTPUT_MODE_CURRENT) { screen_w = w; screen_h = h; }
}
static void out_done(void *d, struct wl_output *o) { (void)d; (void)o; }
static void out_scale(void *d, struct wl_output *o, int32_t f) { (void)d; (void)o; (void)f; }
static const struct wl_output_listener output_listener = { out_geometry, out_mode, out_done, out_scale };

static void reg_global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t ver)
{
    (void)d;
    if (!strcmp(iface, wl_compositor_interface.name))
        compositor = wl_registry_bind(r, name, &wl_compositor_interface, ver < 4 ? ver : 4);
    else if (!strcmp(iface, wl_shm_interface.name))
        shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
    else if (!strcmp(iface, xdg_wm_base_interface.name)) {
        wm_base = wl_registry_bind(r, name, &xdg_wm_base_interface, 1);
        xdg_wm_base_add_listener(wm_base, &wm_listener, NULL);
    } else if (!strcmp(iface, wl_seat_interface.name) && !seat) {
        seat = wl_registry_bind(r, name, &wl_seat_interface, ver < 5 ? ver : 5);
        wl_seat_add_listener(seat, &seat_listener, NULL);
    } else if (!strcmp(iface, wl_output_interface.name) && !output) {
        output = wl_registry_bind(r, name, &wl_output_interface, ver < 2 ? ver : 2);
        wl_output_add_listener(output, &output_listener, NULL);
    } else if (!strcmp(iface, zxdg_decoration_manager_v1_interface.name))
        deco_mgr = wl_registry_bind(r, name, &zxdg_decoration_manager_v1_interface, 1);
}
static void reg_remove(void *d, struct wl_registry *r, uint32_t name) { (void)d; (void)r; (void)name; }
static const struct wl_registry_listener registry_listener = { reg_global, reg_remove };

/* ---------------- event thread ---------------- */

static void *event_thread(void *arg)
{
    (void)arg;
    int fd = wl_display_get_fd(display);
    for (;;) {
        while (wl_display_prepare_read(display) != 0) wl_display_dispatch_pending(display);
        wl_display_flush(display);
        struct pollfd p[2] = { { fd, POLLIN, 0 }, { repeat_fd, POLLIN, 0 } };
        int r = poll(p, repeat_fd >= 0 ? 2 : 1, -1);
        if (r < 0) {
            wl_display_cancel_read(display);
            if (errno == EINTR) continue;
            break;
        }
        if (p[0].revents & POLLIN) {
            if (wl_display_read_events(display) < 0) break;
        } else {
            wl_display_cancel_read(display);
        }
        if (p[0].revents & (POLLERR | POLLHUP)) break;
        wl_display_dispatch_pending(display);
        if (repeat_fd >= 0 && (p[1].revents & POLLIN)) {
            uint64_t n;
            if (read(repeat_fd, &n, sizeof n) == sizeof n && repeat_key)
                for (uint64_t i = 0; i < n && i < 8; i++) emit_key(repeat_key, 1, 1, repeat_time);
        }
    }
    fprintf(stderr, "winbridge: lost the Wayland connection\n");
    return NULL;
}

static int drv_init(const wb_gui_host *h)
{
    host = h;
    display = wl_display_connect(NULL);
    if (!display) display = wl_display_connect("/mnt/wslg/runtime-dir/wayland-0");   /* WSLg as root */
    if (!display) return -1;
    xkb_ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    registry = wl_display_get_registry(display);
    wl_registry_add_listener(registry, &registry_listener, NULL);
    wl_display_roundtrip(display);       /* globals */
    wl_display_roundtrip(display);       /* seat capabilities, output modes */
    if (!compositor || !shm || !wm_base) { wl_display_disconnect(display); display = NULL; return -1; }
    cursor_theme = wl_cursor_theme_load(NULL, 24, shm);
    cursor_surface = wl_compositor_create_surface(compositor);
    repeat_fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    pthread_t t;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    int r = pthread_create(&t, &a, event_thread, NULL);
    pthread_attr_destroy(&a);
    return r == 0 ? 0 : -1;
}

/* ---------------- windows ---------------- */

static void *drv_create(uint32_t win, const char *title, int w, int h)
{
    surf *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->win = win;
    s->pending_w = w;
    s->pending_h = h;
    s->surface = wl_compositor_create_surface(compositor);
    wl_surface_set_user_data(s->surface, s);
    s->xdg = xdg_wm_base_get_xdg_surface(wm_base, s->surface);
    xdg_surface_add_listener(s->xdg, &xdg_listener, s);
    s->top = xdg_surface_get_toplevel(s->xdg);
    xdg_toplevel_add_listener(s->top, &top_listener, s);
    xdg_toplevel_set_title(s->top, title ? title : "");
    xdg_toplevel_set_app_id(s->top, "winbridge");
    if (deco_mgr) {
        s->deco = zxdg_decoration_manager_v1_get_toplevel_decoration(deco_mgr, s->top);
        zxdg_toplevel_decoration_v1_set_mode(s->deco, ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
    }
    return s;
}

static void drv_show(void *p, int visible)
{
    surf *s = p;
    pthread_mutex_lock(&lock);
    s->visible = visible;
    pthread_mutex_unlock(&lock);
    if (visible) {
        wl_surface_commit(s->surface);        /* no buffer: asks for the first configure */
        wl_display_flush(display);
        pthread_mutex_lock(&lock);
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_sec += 2;
        while (!s->configured && pthread_cond_timedwait(&cond, &lock, &ts) == 0) {}
        pthread_mutex_unlock(&lock);
    } else {
        wl_surface_attach(s->surface, NULL, 0, 0);   /* unmap */
        wl_surface_commit(s->surface);
        pthread_mutex_lock(&lock);
        s->mapped = 0;
        s->configured = 0;
        pthread_mutex_unlock(&lock);
        wl_display_flush(display);
    }
}

static void drv_present(void *p, const uint32_t *pixels, int stride, int w, int h, int dx, int dy, int dw, int dh)
{
    surf *s = p;
    if (w <= 0 || h <= 0) return;
    pthread_mutex_lock(&lock);
    if (!s->visible || !s->configured) { pthread_mutex_unlock(&lock); return; }
    shm_buffer *b = get_buffer(s, w, h);
    if (!b) { pthread_mutex_unlock(&lock); return; }
    /* the buffer may hold an older frame: copy everything, damage only the change */
    for (int y = 0; y < h; y++) memcpy(b->pixels + (size_t)y * w, pixels + (size_t)y * stride, (size_t)w * 4);
    b->busy = 1;
    if (!s->mapped) { dx = 0; dy = 0; dw = w; dh = h; }
    s->mapped = 1;
    pthread_mutex_unlock(&lock);
    wl_surface_attach(s->surface, b->buf, 0, 0);
    wl_surface_damage_buffer(s->surface, dx, dy, dw, dh);
    wl_surface_commit(s->surface);
    wl_display_flush(display);
}

static void drv_set_title(void *p, const char *title)
{
    surf *s = p;
    xdg_toplevel_set_title(s->top, title ? title : "");
    wl_display_flush(display);
}

static void drv_destroy(void *p)
{
    surf *s = p;
    pthread_mutex_lock(&lock);
    if (ptr_focus == s) ptr_focus = NULL;
    if (kb_focus == s) { kb_focus = NULL; stop_repeat(); }
    pthread_mutex_unlock(&lock);
    if (s->deco) zxdg_toplevel_decoration_v1_destroy(s->deco);
    xdg_toplevel_destroy(s->top);
    xdg_surface_destroy(s->xdg);
    wl_surface_destroy(s->surface);
    wl_display_flush(display);
    /* buffers may still be referenced by events in flight: leak them with
     * the surf (a window is destroyed once; the amount is bounded) */
}

static void drv_screen_size(int *w, int *h)
{
    *w = screen_w;
    *h = screen_h;
}

static const wb_gui_driver driver = {
    WB_GUI_VERSION, drv_init, drv_create, drv_destroy, drv_set_title, drv_show, drv_present, drv_screen_size,
    wb_text_metrics, wb_text_extent, wb_text_render,
};

__attribute__((visibility("default"))) const wb_gui_driver *wb_gui_driver_get(void)
{
    return &driver;
}
