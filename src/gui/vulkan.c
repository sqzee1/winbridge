/* vulkan.c - Vulkan for vulkan-1.dll (phase 8a), part of winbridge-gui.so.
 * Reached through NtWbUnixCall (include/wb/vkinfo.h).
 *
 * libvulkan.so.1 (the Linux loader) is dlopen'ed on the first call. Every
 * command of spec/vk.spec arrives as 64-bit slots and is called through the
 * generated wrappers of vk_host.c, its function resolved once with
 * vkGetInstanceProcAddr (the loader's trampolines dispatch on the handle).
 *
 * Done by hand, so the program sees what a Windows driver shows:
 *   - extensions: only those of spec/vk.spec marked ok, plus
 *     VK_KHR_win32_surface, which becomes VK_KHR_wayland_surface with a
 *     display and VK_EXT_headless_surface without one; no layers;
 *   - the API version, capped at the 1.3 the thunks know;
 *   - swapchains: FIFO becomes MAILBOX or IMMEDIATE unless WB_VK_VSYNC=1
 *     (Mesa waits for frame callbacks without a timeout, see 7c-6);
 *   - VkAllocationCallbacks never reach the host (Windows-ABI functions).
 * Surfaces for windows are made here for the host (WB_UNIX_VKDRV): a
 * wl_subsurface of the top-level, as GL windows (wb_wl_sub_* in wayland.c).
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define _GNU_SOURCE
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WAYLAND_KHR
#include "gui.h"
#include "wb/glinfo.h"
#include "wb/vkinfo.h"

#include <vulkan/vulkan.h>
#include <wayland-client.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vk_host.c"

#define VK_MAX_API VK_MAKE_API_VERSION(0, 1, 3, VK_HEADER_VERSION)

/* wayland.c */
struct wl_display *wb_wl_display(void);
void *wb_wl_sub_create(void *parent, struct wl_surface **out);
void wb_wl_sub_attach(void *sub, void *parent);
void wb_wl_sub_place(void *sub, int x, int y, int w, int h, int pw, int ph, int scale);
void wb_wl_sub_buffer(void *sub, int bw, int bh);
void wb_wl_sub_commit_parent(void *sub, int pw, int ph);
void wb_wl_sub_destroy(void *sub);

static PFN_vkGetInstanceProcAddr gipa;
static int vk_state;                       /* 0 untried, 1 ok, -1 failed */
static pthread_once_t vk_once = PTHREAD_ONCE_INIT;
static void *vk_fp[WB_VK_NFUNCS];
static VkInstance last_instance;
static int vk_wl;                          /* instances use VK_KHR_wayland_surface */
static int vk_vsync = -1;

static pthread_mutex_t map_lock = PTHREAD_MUTEX_INITIALIZER;
#define MAX_DEVICES 64
static struct { VkDevice dev; VkPhysicalDevice pd; } devices[MAX_DEVICES];

static void vk_load(void)
{
    int state = -1;
    void *h = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!h) { fprintf(stderr, "winbridge: no libvulkan.so.1: %s\n", dlerror()); goto out; }
    gipa = (PFN_vkGetInstanceProcAddr)dlsym(h, "vkGetInstanceProcAddr");
    if (!gipa) goto out;
    const char *v = getenv("WB_VK_VSYNC");
    vk_vsync = v && *v == '1';
    state = 1;
out:
    __atomic_store_n(&vk_state, state, __ATOMIC_RELEASE);
}

static int vk_ready(void)
{
    pthread_once(&vk_once, vk_load);
    return vk_state > 0;
}

static void *inst_fn(VkInstance inst, const char *name) { return vk_ready() ? (void *)gipa(inst, name) : NULL; }

/* the native function of a command */
static void *vk_fn(unsigned id)
{
    void *fn = __atomic_load_n(&vk_fp[id], __ATOMIC_ACQUIRE);
    if (fn || !vk_ready()) return fn;
    VkInstance inst = (vk_flags[id] & VKF_GLOBAL) ? NULL : __atomic_load_n(&last_instance, __ATOMIC_ACQUIRE);
    if (!(vk_flags[id] & VKF_GLOBAL) && !inst) return NULL;
    fn = (void *)gipa(inst, vk_names[id]);
    if (fn) __atomic_store_n(&vk_fp[id], fn, __ATOMIC_RELEASE);
    return fn;
}

static void set_result(unsigned id, uint64_t *s, int64_t r) { s[vk_nargs[id]] = (uint64_t)r; }

static int call_native(unsigned id, uint64_t *s)
{
    void *fn = vk_fn(id);
    if (!fn || vk_wrap_of[id] < 0) { set_result(id, s, VK_ERROR_INITIALIZATION_FAILED); return 0; }
    vk_wraps[vk_wrap_of[id]](fn, s);
    return 0;
}

static int listed(const char *const *list, const char *name)
{
    for (; *list; list++) if (!strcmp(*list, name)) return 1;
    return 0;
}

static uint32_t clamp_version(uint32_t v)
{
    if (VK_API_VERSION_MAJOR(v) > 1 || (VK_API_VERSION_MAJOR(v) == 1 && VK_API_VERSION_MINOR(v) > 3)) return VK_MAX_API;
    return v;
}

/* copy out a list with the usual count/VK_INCOMPLETE rules */
static VkResult give(const VkExtensionProperties *src, uint32_t n, uint32_t *count, VkExtensionProperties *out)
{
    if (!count) return VK_ERROR_INITIALIZATION_FAILED;
    if (!out) { *count = n; return VK_SUCCESS; }
    uint32_t k = *count < n ? *count : n;
    memcpy(out, src, k * sizeof *src);
    *count = k;
    return k < n ? VK_INCOMPLETE : VK_SUCCESS;
}

/* the native instance extensions (once) */
static VkExtensionProperties *native_iexts;
static uint32_t native_niexts;
static pthread_once_t iext_once = PTHREAD_ONCE_INIT;

static void load_iexts(void)
{
    PFN_vkEnumerateInstanceExtensionProperties f = (PFN_vkEnumerateInstanceExtensionProperties)inst_fn(NULL, "vkEnumerateInstanceExtensionProperties");
    uint32_t n = 0;
    if (!f || f(NULL, &n, NULL) != VK_SUCCESS || !n) return;
    VkExtensionProperties *p = calloc(n, sizeof *p);
    if (p && f(NULL, &n, p) >= 0) { native_iexts = p; native_niexts = n; } else free(p);
}

static int native_iext(const char *name)
{
    pthread_once(&iext_once, load_iexts);
    for (uint32_t i = 0; i < native_niexts; i++) if (!strcmp(native_iexts[i].extensionName, name)) return 1;
    return 0;
}

static int want_wayland(void)
{
    const char *h = getenv("WB_VK_HEADLESS");
    return wb_wl_display() && !(h && *h == '1') && native_iext(VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME);
}

static int has_win32_surface(void)
{
    return native_iext(VK_KHR_SURFACE_EXTENSION_NAME) &&
           (want_wayland() || native_iext(VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME));
}

static VkResult enum_instance_exts(const char *layer, uint32_t *count, VkExtensionProperties *out)
{
    if (layer) return VK_ERROR_LAYER_NOT_PRESENT;
    pthread_once(&iext_once, load_iexts);
    VkExtensionProperties *list = calloc(native_niexts + 1, sizeof *list);
    if (!list) return VK_ERROR_OUT_OF_HOST_MEMORY;
    uint32_t n = 0;
    for (uint32_t i = 0; i < native_niexts; i++)
        if (listed(vk_instance_exts, native_iexts[i].extensionName)) list[n++] = native_iexts[i];
    if (has_win32_surface()) {
        snprintf(list[n].extensionName, sizeof list[n].extensionName, "%s", "VK_KHR_win32_surface");
        list[n++].specVersion = 6;
    }
    VkResult r = give(list, n, count, out);
    free(list);
    return r;
}

static VkResult enum_device_exts(VkPhysicalDevice pd, const char *layer, uint32_t *count, VkExtensionProperties *out)
{
    if (layer) return VK_ERROR_LAYER_NOT_PRESENT;
    PFN_vkEnumerateDeviceExtensionProperties f = (PFN_vkEnumerateDeviceExtensionProperties)vk_fn(WB_VK_vkEnumerateDeviceExtensionProperties);
    uint32_t n = 0;
    if (!f) return VK_ERROR_INITIALIZATION_FAILED;
    VkResult r = f(pd, NULL, &n, NULL);
    if (r != VK_SUCCESS) return r;
    VkExtensionProperties *list = calloc(n + 1, sizeof *list);
    if (!list) return VK_ERROR_OUT_OF_HOST_MEMORY;
    if ((r = f(pd, NULL, &n, list)) < 0) { free(list); return r; }
    uint32_t k = 0;
    for (uint32_t i = 0; i < n; i++) if (listed(vk_device_exts, list[i].extensionName)) list[k++] = list[i];
    r = give(list, k, count, out);
    free(list);
    return r;
}

static VkResult create_instance(const VkInstanceCreateInfo *ci, VkInstance *out)
{
    PFN_vkCreateInstance f = (PFN_vkCreateInstance)vk_fn(WB_VK_vkCreateInstance);
    if (!f || !ci) return VK_ERROR_INITIALIZATION_FAILED;
    const char **names = calloc(ci->enabledExtensionCount + 1, sizeof *names);
    if (!names) return VK_ERROR_OUT_OF_HOST_MEMORY;
    uint32_t n = 0;
    int wl = want_wayland();
    VkResult r = VK_SUCCESS;
    for (uint32_t i = 0; i < ci->enabledExtensionCount; i++) {
        const char *e = ci->ppEnabledExtensionNames[i];
        if (!strcmp(e, "VK_KHR_win32_surface")) {
            if (!has_win32_surface()) { r = VK_ERROR_EXTENSION_NOT_PRESENT; break; }
            names[n++] = wl ? VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME : VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME;
        } else if (listed(vk_instance_exts, e) && native_iext(e)) {
            names[n++] = e;
        } else {
            if (getenv("WB_DEBUG")) fprintf(stderr, "winbridge: vkCreateInstance: no %s\n", e);
            r = VK_ERROR_EXTENSION_NOT_PRESENT;
            break;
        }
    }
    if (r == VK_SUCCESS) {
        VkInstanceCreateInfo c = *ci;
        c.enabledLayerCount = 0;
        c.ppEnabledLayerNames = NULL;
        c.enabledExtensionCount = n;
        c.ppEnabledExtensionNames = names;
        r = f(&c, NULL, out);
        if (r == VK_SUCCESS) {
            __atomic_store_n(&last_instance, *out, __ATOMIC_RELEASE);
            vk_wl = wl;
            if (getenv("WB_DEBUG")) fprintf(stderr, "winbridge: Vulkan instance, %s surfaces\n", wl ? "Wayland" : "headless");
        } else if (getenv("WB_DEBUG")) {
            fprintf(stderr, "winbridge: vkCreateInstance failed (%d), api 0x%x, %u extensions:", (int)r,
                    ci->pApplicationInfo ? ci->pApplicationInfo->apiVersion : 0, n);
            for (uint32_t i = 0; i < n; i++) fprintf(stderr, " %s", names[i]);
            fprintf(stderr, "\n");
        }
    }
    free(names);
    return r;
}

static VkResult create_device(VkPhysicalDevice pd, const VkDeviceCreateInfo *ci, VkDevice *out)
{
    PFN_vkCreateDevice f = (PFN_vkCreateDevice)vk_fn(WB_VK_vkCreateDevice);
    if (!f || !ci) return VK_ERROR_INITIALIZATION_FAILED;
    for (uint32_t i = 0; i < ci->enabledExtensionCount; i++)
        if (!listed(vk_device_exts, ci->ppEnabledExtensionNames[i])) {
            if (getenv("WB_DEBUG")) fprintf(stderr, "winbridge: vkCreateDevice: no %s\n", ci->ppEnabledExtensionNames[i]);
            return VK_ERROR_EXTENSION_NOT_PRESENT;
        }
    VkDeviceCreateInfo c = *ci;
    c.enabledLayerCount = 0;
    c.ppEnabledLayerNames = NULL;
    VkResult r = f(pd, &c, NULL, out);
    if (r == VK_SUCCESS) {
        pthread_mutex_lock(&map_lock);
        for (int i = 0; i < MAX_DEVICES; i++) if (!devices[i].dev) { devices[i].dev = *out; devices[i].pd = pd; break; }
        pthread_mutex_unlock(&map_lock);
    }
    return r;
}

static VkPhysicalDevice device_pd(VkDevice d)
{
    VkPhysicalDevice pd = NULL;
    pthread_mutex_lock(&map_lock);
    for (int i = 0; i < MAX_DEVICES; i++) if (devices[i].dev == d) { pd = devices[i].pd; break; }
    pthread_mutex_unlock(&map_lock);
    return pd;
}

static VkResult create_swapchain(VkDevice dev, const VkSwapchainCreateInfoKHR *ci, VkSwapchainKHR *out)
{
    PFN_vkCreateSwapchainKHR f = (PFN_vkCreateSwapchainKHR)vk_fn(WB_VK_vkCreateSwapchainKHR);
    if (!f || !ci) return VK_ERROR_INITIALIZATION_FAILED;
    VkSwapchainCreateInfoKHR c = *ci;
    VkPhysicalDevice pd = device_pd(dev);
    PFN_vkGetPhysicalDeviceSurfacePresentModesKHR modes_fn =
        (PFN_vkGetPhysicalDeviceSurfacePresentModesKHR)inst_fn(last_instance, "vkGetPhysicalDeviceSurfacePresentModesKHR");
    if (!vk_vsync && pd && modes_fn && (c.presentMode == VK_PRESENT_MODE_FIFO_KHR || c.presentMode == VK_PRESENT_MODE_FIFO_RELAXED_KHR)) {
        VkPresentModeKHR modes[16];
        uint32_t n = 16;
        if (modes_fn(pd, c.surface, &n, modes) >= 0) {
            int mailbox = 0, immediate = 0;
            for (uint32_t i = 0; i < n; i++) {
                mailbox |= modes[i] == VK_PRESENT_MODE_MAILBOX_KHR;
                immediate |= modes[i] == VK_PRESENT_MODE_IMMEDIATE_KHR;
            }
            if (mailbox) c.presentMode = VK_PRESENT_MODE_MAILBOX_KHR;
            else if (immediate) c.presentMode = VK_PRESENT_MODE_IMMEDIATE_KHR;
        }
    }
    return f(dev, &c, NULL, out);
}

static int manual(unsigned id, uint64_t *s)
{
    VkResult r;
    switch (id) {
    case WB_VK_vkCreateInstance:
        r = create_instance((const VkInstanceCreateInfo *)(uintptr_t)s[0], (VkInstance *)(uintptr_t)s[2]);
        break;
    case WB_VK_vkDestroyInstance: {
        VkInstance inst = (VkInstance)(uintptr_t)s[0];
        call_native(id, s);
        __atomic_compare_exchange_n(&last_instance, &inst, NULL, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
        return 0;
    }
    case WB_VK_vkEnumerateInstanceExtensionProperties:
        r = enum_instance_exts((const char *)(uintptr_t)s[0], (uint32_t *)(uintptr_t)s[1], (VkExtensionProperties *)(uintptr_t)s[2]);
        break;
    case WB_VK_vkEnumerateDeviceExtensionProperties:
        r = enum_device_exts((VkPhysicalDevice)(uintptr_t)s[0], (const char *)(uintptr_t)s[1], (uint32_t *)(uintptr_t)s[2],
                             (VkExtensionProperties *)(uintptr_t)s[3]);
        break;
    case WB_VK_vkEnumerateInstanceLayerProperties:
        *(uint32_t *)(uintptr_t)s[0] = 0;
        r = VK_SUCCESS;
        break;
    case WB_VK_vkEnumerateDeviceLayerProperties:
        *(uint32_t *)(uintptr_t)s[1] = 0;
        r = VK_SUCCESS;
        break;
    case WB_VK_vkEnumerateInstanceVersion: {
        uint32_t *v = (uint32_t *)(uintptr_t)s[0];
        PFN_vkEnumerateInstanceVersion f = (PFN_vkEnumerateInstanceVersion)vk_fn(id);
        r = f ? f(v) : (*v = VK_API_VERSION_1_0, VK_SUCCESS);
        if (r == VK_SUCCESS) *v = clamp_version(*v);
        break;
    }
    case WB_VK_vkGetPhysicalDeviceProperties:
        call_native(id, s);
        if (s[1]) ((VkPhysicalDeviceProperties *)(uintptr_t)s[1])->apiVersion =
            clamp_version(((VkPhysicalDeviceProperties *)(uintptr_t)s[1])->apiVersion);
        return 0;
    case WB_VK_vkGetPhysicalDeviceProperties2:
    case WB_VK_vkGetPhysicalDeviceProperties2KHR:
        call_native(id, s);
        if (s[1]) ((VkPhysicalDeviceProperties2 *)(uintptr_t)s[1])->properties.apiVersion =
            clamp_version(((VkPhysicalDeviceProperties2 *)(uintptr_t)s[1])->properties.apiVersion);
        return 0;
    case WB_VK_vkCreateDevice:
        r = create_device((VkPhysicalDevice)(uintptr_t)s[0], (const VkDeviceCreateInfo *)(uintptr_t)s[1], (VkDevice *)(uintptr_t)s[3]);
        break;
    case WB_VK_vkDestroyDevice: {
        VkDevice d = (VkDevice)(uintptr_t)s[0];
        call_native(id, s);
        pthread_mutex_lock(&map_lock);
        for (int i = 0; i < MAX_DEVICES; i++) if (d && devices[i].dev == d) devices[i].dev = NULL;
        pthread_mutex_unlock(&map_lock);
        return 0;
    }
    case WB_VK_vkCreateSwapchainKHR:
        r = create_swapchain((VkDevice)(uintptr_t)s[0], (const VkSwapchainCreateInfoKHR *)(uintptr_t)s[1],
                             (VkSwapchainKHR *)(uintptr_t)s[3]);
        break;
    default:
        return call_native(id, s);
    }
    set_result(id, s, r);
    return 0;
}

static int find_command(const char *name)
{
    for (int i = 0; i < WB_VK_NFUNCS; i++) if (!strcmp(vk_names[i], name)) return i;
    return -1;
}

static int proc_query(wb_vk_proc_query *q)
{
    q->found = 0;
    int id = q->name ? find_command(q->name) : -1;
    if (id < 0 || !vk_ready()) return 0;
    if (vk_flags[id] & VKF_GLOBAL) { q->found = 1; return 0; }
    if (!q->handle) return 0;
    if (id == WB_VK_vkCreateWin32SurfaceKHR || id == WB_VK_vkGetPhysicalDeviceWin32PresentationSupportKHR) {
        q->found = !q->device;
        return 0;
    }
    if (q->device) {
        PFN_vkGetDeviceProcAddr gdpa = (PFN_vkGetDeviceProcAddr)inst_fn(last_instance, "vkGetDeviceProcAddr");
        q->found = gdpa && gdpa((VkDevice)q->handle, q->name) != NULL;
    } else {
        q->found = gipa((VkInstance)q->handle, q->name) != NULL;
    }
    return 0;
}

int wb_vk_call(uint32_t id, void *params)
{
    if (id == WB_VK_OP_PROC) return params ? proc_query(params) : -1;
    uint64_t *s = params;
    if (id >= WB_VK_NFUNCS || !s) return -1;
    if (!vk_ready()) { set_result(id, s, VK_ERROR_INITIALIZATION_FAILED); return 0; }
    if (vk_flags[id] & VKF_MANUAL) return manual(id, s);
    return call_native(id, s);
}

/* ---------------- surfaces for the host ---------------- */

static void create_surface(wb_vkdrv_surface *p)
{
    VkInstance inst = p->instance;
    VkSurfaceKHR surf = VK_NULL_HANDLE;
    p->sub = NULL;
    p->surface = 0;
    if (vk_wl) {
        struct wl_surface *ws = NULL;
        PFN_vkCreateWaylandSurfaceKHR f = (PFN_vkCreateWaylandSurfaceKHR)inst_fn(inst, "vkCreateWaylandSurfaceKHR");
        void *sub = f ? wb_wl_sub_create(p->parent, &ws) : NULL;
        if (!sub) { p->result = VK_ERROR_INITIALIZATION_FAILED; return; }
        VkWaylandSurfaceCreateInfoKHR ci = { VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR, NULL, 0, wb_wl_display(), ws };
        p->result = f(inst, &ci, NULL, &surf);
        if (p->result != VK_SUCCESS) { wb_wl_sub_destroy(sub); return; }
        if (p->parent) wb_wl_sub_place(sub, p->x, p->y, p->w, p->h, p->pw, p->ph, p->scale120);
        p->sub = sub;
    } else {
        PFN_vkCreateHeadlessSurfaceEXT f = (PFN_vkCreateHeadlessSurfaceEXT)inst_fn(inst, "vkCreateHeadlessSurfaceEXT");
        VkHeadlessSurfaceCreateInfoEXT ci = { VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT, NULL, 0 };
        p->result = f ? f(inst, &ci, NULL, &surf) : VK_ERROR_INITIALIZATION_FAILED;
    }
    p->surface = (uint64_t)surf;
}

static int vkdrv_call(uint32_t op, void *params)
{
    if (!vk_ready() || !params) return -1;
    switch (op) {
    case WB_VKDRV_CREATE_SURFACE:
        create_surface(params);
        return 0;
    case WB_VKDRV_DESTROY_SURFACE: {
        wb_vkdrv_surface *p = params;
        PFN_vkDestroySurfaceKHR f = (PFN_vkDestroySurfaceKHR)inst_fn(p->instance, "vkDestroySurfaceKHR");
        if (f && p->surface) f(p->instance, (VkSurfaceKHR)p->surface, NULL);
        if (p->sub) wb_wl_sub_destroy(p->sub);
        return 0;
    }
    case WB_VKDRV_PLACE: {
        wb_vkdrv_surface *p = params;
        if (!p->sub) return 0;
        wb_wl_sub_attach(p->sub, p->parent);
        wb_wl_sub_buffer(p->sub, p->bw, p->bh);
        if (p->parent) wb_wl_sub_place(p->sub, p->x, p->y, p->w, p->h, p->pw, p->ph, p->scale120);
        return 0;
    }
    case WB_VKDRV_COMMIT_PARENT: {
        wb_vkdrv_surface *p = params;
        if (p->sub) wb_wl_sub_commit_parent(p->sub, p->pw, p->ph);
        return 0;
    }
    case WB_VKDRV_PRESENT_SUPPORT: {
        wb_vkdrv_support *p = params;
        p->supported = 1;
        if (vk_wl) {
            PFN_vkGetPhysicalDeviceWaylandPresentationSupportKHR f = (PFN_vkGetPhysicalDeviceWaylandPresentationSupportKHR)
                inst_fn(last_instance, "vkGetPhysicalDeviceWaylandPresentationSupportKHR");
            p->supported = f ? f(p->pdev, p->qfi, wb_wl_display()) : 0;
        }
        return 0;
    }
    }
    return -1;
}

int wb_vk_unix_call(uint32_t lib, uint32_t func, void *params)
{
    return lib == WB_UNIX_VKDRV ? vkdrv_call(func, params) : wb_vk_call(func, params);
}
