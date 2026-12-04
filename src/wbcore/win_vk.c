/* win_vk.c - the window-system half of Vulkan (phase 8a)
 *
 * vulkan-1.dll sends the commands that involve windows here
 * (WB_UNIX_VKWSI, include/wb/vkinfo.h); everything else goes straight to
 * the driver. The host owns:
 *
 *   - VkSurfaceKHR of an HWND (VK_KHR_win32_surface): the driver makes a
 *     wl_subsurface of the top-level with a Wayland VkSurfaceKHR on it, or a
 *     headless one without a display. Made before the window is shown (as
 *     D3D programs do), it stays off screen until the first present.
 *   - surface capabilities as Windows reports them: the current extent is
 *     the window's client size (Wayland leaves it to the program), and the
 *     minimum and maximum extents equal it;
 *   - present: the subsurface follows the window (place, crop, scale), the
 *     top-level is committed with the frame when their sizes agree, and a
 *     swapchain whose size no longer matches the window gets
 *     VK_SUBOPTIMAL_KHR, so the program recreates it.
 *
 * Lock order: vk_lock, then win_lock.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define _GNU_SOURCE
#define VK_NO_PROTOTYPES
#include "win_private.h"
#include "wb/glinfo.h"
#include "wb/vkinfo.h"
#include "vk_ids.h"

#include <vulkan/vulkan_core.h>

#define MAX_VK_SURFACES   256
#define MAX_VK_SWAPCHAINS 256

/* VkWin32SurfaceCreateInfoKHR, as the program lays it out */
typedef struct {
    VkStructureType sType;
    const void     *pNext;
    VkFlags         flags;
    void           *hinstance;
    uint64_t        hwnd;
} win32_surface_info;

typedef struct {
    uint64_t surface;              /* 0: free */
    uint32_t hwnd;
    void    *instance, *sub, *parent;
    uint32_t bw, bh;               /* extent of the swapchain last presented */
} vk_surf;

typedef struct {
    uint64_t swapchain;            /* 0: free */
    int      surf;                 /* index in vk_surfs */
    uint32_t w, h;
} vk_swap;

static pthread_mutex_t vk_lock = PTHREAD_MUTEX_INITIALIZER;
static vk_surf vk_surfs[MAX_VK_SURFACES];
static vk_swap vk_swaps[MAX_VK_SWAPCHAINS];
static int vk_nsurfs;              /* ever made: the window hooks have work */

static int vk(uint32_t id, uint64_t *s)
{
    const wb_gui_driver *d = gui_driver();
    return d ? d->unix_call(WB_UNIX_VK, id, s) : -1;
}

static int vkdrv(uint32_t op, void *p)
{
    const wb_gui_driver *d = gui_driver();
    return d ? d->unix_call(WB_UNIX_VKDRV, op, p) : -1;
}

static vk_surf *find_surf(uint64_t surface)
{
    for (int i = 0; i < MAX_VK_SURFACES; i++) if (surface && vk_surfs[i].surface == surface) return &vk_surfs[i];
    return NULL;
}

static vk_swap *find_swap(uint64_t sc)
{
    for (int i = 0; i < MAX_VK_SWAPCHAINS; i++) if (sc && vk_swaps[i].swapchain == sc) return &vk_swaps[i];
    return NULL;
}

/* where a surface's window is now; vk_lock held */
static wb_vkdrv_surface place(vk_surf *vs, placement *out)
{
    placement p = place_of(vs->hwnd);
    wb_vkdrv_surface d = { 0 };
    d.instance = vs->instance;
    d.sub = vs->sub;
    d.surface = vs->surface;
    d.bw = (int32_t)vs->bw;
    d.bh = (int32_t)vs->bh;
    if (p.ok) {
        d.parent = p.parent;
        d.x = p.x; d.y = p.y; d.w = p.w; d.h = p.h;
        d.scale120 = p.scale; d.pw = p.pw; d.ph = p.ph;
    }
    if (out) *out = p;
    return d;
}

static void replace(vk_surf *vs)
{
    if (!vs->sub) return;
    wb_vkdrv_surface d = place(vs, NULL);
    vs->parent = d.parent;
    vkdrv(WB_VKDRV_PLACE, &d);
}

/* the client size Windows reports as the surface's extent */
static void fix_caps(vk_surf *vs, VkSurfaceCapabilitiesKHR *c)
{
    placement p = place_of(vs->hwnd);
    if (!p.ok || !c) return;
    pthread_mutex_lock(&win_lock);
    wwin *w = get_win(vs->hwnd);
    uint32_t cw = w ? (uint32_t)(client_w(w) > 0 ? client_w(w) : 0) : 0;
    uint32_t ch = w ? (uint32_t)(client_h(w) > 0 ? client_h(w) : 0) : 0;
    pthread_mutex_unlock(&win_lock);
    c->currentExtent = (VkExtent2D){ cw, ch };
    c->minImageExtent = c->currentExtent;
    c->maxImageExtent = c->currentExtent;
}

static NTSTATUS ok_or(int r) { return r == 0 ? STATUS_SUCCESS : STATUS_NOT_SUPPORTED; }

/* WB_FPS=1: per swapchain (and per GL window, key with bit 60), presents per
 * second, the time the present blocks and the longest gap, every 2 s */
uint64_t fps_now_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000 + (uint64_t)t.tv_nsec / 1000;
}

void fps_note(uint64_t sc, uint32_t w, uint32_t h, uint64_t blocked_us)
{
    static int on = -1;
    if (on < 0) on = getenv("WB_FPS") != NULL;
    if (!on) return;
    static struct { uint64_t sc, n, blocked, worst, gap_worst, last; uint32_t w, h; } st[32];
    static uint64_t since;
    static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&m);
    uint64_t now = fps_now_us();
    if (!since) since = now;
    int i;
    for (i = 0; i < 32 && st[i].sc && st[i].sc != sc; i++) {}
    if (i < 32) {
        if (!st[i].sc) st[i].sc = sc;
        st[i].n++;
        st[i].blocked += blocked_us;
        if (blocked_us > st[i].worst) st[i].worst = blocked_us;
        if (st[i].last && now - st[i].last > st[i].gap_worst) st[i].gap_worst = now - st[i].last;
        st[i].last = now;
        st[i].w = w; st[i].h = h;
    }
    if (now - since >= 2000000) {
        double secs = (now - since) / 1e6;
        int keep = 0;
        for (int k = 0; k < 32 && st[k].sc; k++) {
            if (!st[k].n) continue;                 /* quiet for 2 s: its slot goes */
            fprintf(stderr, "[fps] %s %#llx %ux%u: %.1f fps, present blocks avg %.2f ms max %.2f ms, worst gap %.1f ms\n",
                    (st[k].sc >> 60) ? "gl" : "vk", (unsigned long long)(st[k].sc & ~(0xfULL << 60)), st[k].w, st[k].h,
                    st[k].n / secs, st[k].blocked / 1000.0 / st[k].n, st[k].worst / 1000.0, st[k].gap_worst / 1000.0);
            st[k].n = st[k].blocked = st[k].worst = st[k].gap_worst = 0;
            st[keep++] = st[k];
        }
        for (int k = keep; k < 32; k++) st[k].sc = 0;
        since = now;
    }
    pthread_mutex_unlock(&m);
}

NTSTATUS vk_wsi_call(ULONG func, PVOID params)
{
    uint64_t *s = params;
    switch (func) {
    case WB_VK_vkCreateWin32SurfaceKHR: {
        const win32_surface_info *ci = (const win32_surface_info *)(uintptr_t)s[1];
        uint64_t *out = (uint64_t *)(uintptr_t)s[3];
        s[4] = (uint64_t)(int64_t)VK_ERROR_INITIALIZATION_FAILED;
        if (!ci || !out) return STATUS_SUCCESS;
        display();
        pthread_mutex_lock(&win_lock);
        int valid = get_win(ci->hwnd) != NULL;
        pthread_mutex_unlock(&win_lock);
        if (!valid) return STATUS_SUCCESS;
        pthread_mutex_lock(&vk_lock);
        vk_surf *vs = NULL;
        for (int i = 0; i < MAX_VK_SURFACES && !vs; i++) if (!vk_surfs[i].surface) vs = &vk_surfs[i];
        if (vs) {
            vk_surf tmp = { 0, (uint32_t)ci->hwnd, (void *)(uintptr_t)s[0], NULL, NULL, 0, 0 };
            wb_vkdrv_surface d = place(&tmp, NULL);
            if (vkdrv(WB_VKDRV_CREATE_SURFACE, &d) == 0 && d.result == VK_SUCCESS && d.surface) {
                *vs = (vk_surf){ d.surface, tmp.hwnd, tmp.instance, d.sub, d.parent, 0, 0 };
                __atomic_store_n(&vk_nsurfs, 1, __ATOMIC_RELEASE);
                *out = d.surface;
            }
            s[4] = (uint64_t)(int64_t)d.result;
        } else {
            s[4] = (uint64_t)(int64_t)VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        pthread_mutex_unlock(&vk_lock);
        return STATUS_SUCCESS;
    }
    case WB_VK_vkDestroySurfaceKHR: {
        pthread_mutex_lock(&vk_lock);
        vk_surf *vs = find_surf(s[1]);
        if (vs) {
            wb_vkdrv_surface d = { 0 };
            d.instance = (void *)(uintptr_t)s[0];
            d.surface = vs->surface;
            d.sub = vs->sub;
            vkdrv(WB_VKDRV_DESTROY_SURFACE, &d);
            for (int i = 0; i < MAX_VK_SWAPCHAINS; i++)
                if (vk_swaps[i].swapchain && &vk_surfs[vk_swaps[i].surf] == vs) vk_swaps[i].surf = -1;
            memset(vs, 0, sizeof *vs);
        }
        pthread_mutex_unlock(&vk_lock);
        return vs || !s[1] ? STATUS_SUCCESS : ok_or(vk(func, s));
    }
    case WB_VK_vkGetPhysicalDeviceWin32PresentationSupportKHR: {
        display();
        wb_vkdrv_support q = { (void *)(uintptr_t)s[0], (uint32_t)s[1], 0 };
        vkdrv(WB_VKDRV_PRESENT_SUPPORT, &q);
        s[2] = q.supported;
        return STATUS_SUCCESS;
    }
    case WB_VK_vkGetPhysicalDeviceSurfaceCapabilitiesKHR: {
        int r = vk(func, s);
        if (r == 0 && (int32_t)s[3] == VK_SUCCESS) {
            pthread_mutex_lock(&vk_lock);
            vk_surf *vs = find_surf(s[1]);
            if (vs) fix_caps(vs, (VkSurfaceCapabilitiesKHR *)(uintptr_t)s[2]);
            pthread_mutex_unlock(&vk_lock);
        }
        return ok_or(r);
    }
    case WB_VK_vkGetPhysicalDeviceSurfaceCapabilities2KHR: {
        int r = vk(func, s);
        const VkPhysicalDeviceSurfaceInfo2KHR *si = (const VkPhysicalDeviceSurfaceInfo2KHR *)(uintptr_t)s[1];
        VkSurfaceCapabilities2KHR *c2 = (VkSurfaceCapabilities2KHR *)(uintptr_t)s[2];
        if (r == 0 && (int32_t)s[3] == VK_SUCCESS && si && c2) {
            pthread_mutex_lock(&vk_lock);
            vk_surf *vs = find_surf((uint64_t)si->surface);
            if (vs) fix_caps(vs, &c2->surfaceCapabilities);
            pthread_mutex_unlock(&vk_lock);
        }
        return ok_or(r);
    }
    case WB_VK_vkCreateSwapchainKHR: {
        int r = vk(func, s);
        const VkSwapchainCreateInfoKHR *ci = (const VkSwapchainCreateInfoKHR *)(uintptr_t)s[1];
        uint64_t *out = (uint64_t *)(uintptr_t)s[3];
        if (r == 0 && (int32_t)s[4] == VK_SUCCESS && ci && out) {
            pthread_mutex_lock(&vk_lock);
            vk_surf *vs = find_surf((uint64_t)ci->surface);
            for (int i = 0; i < MAX_VK_SWAPCHAINS; i++)
                if (!vk_swaps[i].swapchain) {
                    vk_swaps[i] = (vk_swap){ *out, vs ? (int)(vs - vk_surfs) : -1, ci->imageExtent.width, ci->imageExtent.height };
                    break;
                }
            pthread_mutex_unlock(&vk_lock);
        }
        return ok_or(r);
    }
    case WB_VK_vkDestroySwapchainKHR: {
        pthread_mutex_lock(&vk_lock);
        vk_swap *sw = find_swap(s[1]);
        if (sw) memset(sw, 0, sizeof *sw);
        pthread_mutex_unlock(&vk_lock);
        return ok_or(vk(func, s));
    }
    case WB_VK_vkQueuePresentKHR: {
        const VkPresentInfoKHR *pi = (const VkPresentInfoKHR *)(uintptr_t)s[1];
        if (!pi) return ok_or(vk(func, s));
        int stale = 0;
        uint32_t n = pi->swapchainCount;
        wb_vkdrv_surface commits[16];
        int ncommit = 0;
        pthread_mutex_lock(&vk_lock);
        for (uint32_t i = 0; i < n; i++) {
            vk_swap *sw = find_swap((uint64_t)pi->pSwapchains[i]);
            if (!sw || sw->surf < 0) continue;
            vk_surf *vs = &vk_surfs[sw->surf];
            placement p;
            wb_vkdrv_surface d = place(vs, &p);
            if (p.ok && ((uint32_t)p.w != sw->w || (uint32_t)p.h != sw->h)) stale = 1;
            vs->bw = sw->w;                      /* this present shows images of the swapchain's size */
            vs->bh = sw->h;
            d.bw = (int32_t)sw->w;
            d.bh = (int32_t)sw->h;
            if (vs->sub) {
                vs->parent = d.parent;
                vkdrv(WB_VKDRV_PLACE, &d);
                if (ncommit < 16) commits[ncommit++] = d;
            }
        }
        pthread_mutex_unlock(&vk_lock);
        uint64_t t0 = fps_now_us();
        int r = vk(func, s);
        uint64_t t1 = fps_now_us();
        for (int i = 0; i < ncommit; i++) vkdrv(WB_VKDRV_COMMIT_PARENT, &commits[i]);
        for (uint32_t i = 0; i < n; i++) {
            vk_swap *sw = find_swap((uint64_t)pi->pSwapchains[i]);
            fps_note((uint64_t)pi->pSwapchains[i], sw ? sw->w : 0, sw ? sw->h : 0, t1 - t0);
        }
        if (r == 0 && stale && (int32_t)s[2] == VK_SUCCESS) s[2] = (uint64_t)(int64_t)VK_SUBOPTIMAL_KHR;
        return ok_or(r);
    }
    }
    return STATUS_INVALID_PARAMETER;
}

/* a window moved or changed size (call without win_lock) */
void vk_windows_moved(void)
{
    if (!__atomic_load_n(&vk_nsurfs, __ATOMIC_ACQUIRE)) return;
    pthread_mutex_lock(&vk_lock);
    for (int i = 0; i < MAX_VK_SURFACES; i++) if (vk_surfs[i].surface) replace(&vk_surfs[i]);
    pthread_mutex_unlock(&vk_lock);
}

/* DestroyWindow: its surfaces leave the screen (the program still destroys them) */
void vk_window_destroyed(uint32_t hwnd)
{
    if (!__atomic_load_n(&vk_nsurfs, __ATOMIC_ACQUIRE)) return;
    pthread_mutex_lock(&vk_lock);
    for (int i = 0; i < MAX_VK_SURFACES; i++)
        if (vk_surfs[i].surface && vk_surfs[i].hwnd == hwnd && vk_surfs[i].sub) {
            wb_vkdrv_surface d = { 0 };
            d.sub = vk_surfs[i].sub;
            vkdrv(WB_VKDRV_PLACE, &d);           /* parent NULL: detached */
            vk_surfs[i].parent = NULL;
            vk_surfs[i].hwnd = 0;
        }
    pthread_mutex_unlock(&vk_lock);
}
