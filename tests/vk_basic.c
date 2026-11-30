/* vk_basic.c - phase 8a: vulkan-1.dll. Version, extensions as a Windows
 * driver shows them, instance and device, vkGet*ProcAddr, a clear read back
 * through a buffer, and a swapchain on a window: VK_KHR_win32_surface, the
 * window's client size as the surface extent, present, and a resize that
 * the program learns about from present.
 *
 * Runs without a display (a headless surface under the window). Nothing
 * printed depends on the driver; the output was checked on Windows 10/11.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "testlib.h"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"   /* { sType } initializers */
#define VK_USE_PLATFORM_WIN32_KHR
#include <vulkan/vulkan.h>

TESTLIB_CRT

static int t_streq(const char *a, const char *b)
{
    while (*a && *a == *b) a++, b++;
    return *a == *b;
}

static int has_ext(const VkExtensionProperties *e, uint32_t n, const char *name)
{
    for (uint32_t i = 0; i < n; i++) if (t_streq(e[i].extensionName, name)) return 1;
    return 0;
}

static VkInstance inst;
static VkPhysicalDevice pd;
static VkDevice dev;
static VkQueue queue;
static uint32_t qfi;
static VkCommandPool pool;

static uint32_t mem_type(uint32_t bits, VkMemoryPropertyFlags want)
{
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
    return ~0u;
}

static VkCommandBuffer begin(void)
{
    VkCommandBufferAllocateInfo ai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    ai.commandPool = pool;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    VkCommandBuffer cb = VK_NULL_HANDLE;
    vkAllocateCommandBuffers(dev, &ai, &cb);
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cb, &bi);
    return cb;
}

static VkResult finish(VkCommandBuffer cb, VkSemaphore wait, VkSemaphore signal)
{
    vkEndCommandBuffer(cb);
    VkPipelineStageFlags stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cb;
    if (wait) { si.waitSemaphoreCount = 1; si.pWaitSemaphores = &wait; si.pWaitDstStageMask = &stage; }
    if (signal) { si.signalSemaphoreCount = 1; si.pSignalSemaphores = &signal; }
    VkResult r = vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE);
    vkQueueWaitIdle(queue);
    vkFreeCommandBuffers(dev, pool, 1, &cb);
    return r;
}

static void barrier(VkCommandBuffer cb, VkImage img, VkImageLayout from, VkImageLayout to)
{
    VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    b.srcAccessMask = from == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL ? VK_ACCESS_TRANSFER_WRITE_BIT : 0;
    b.dstAccessMask = to == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL ? VK_ACCESS_TRANSFER_WRITE_BIT
                    : to == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL ? VK_ACCESS_TRANSFER_READ_BIT : 0;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange = (VkImageSubresourceRange){ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL, 0, NULL, 1, &b);
}

/* ---- a clear, copied into a buffer the CPU reads */
static void offscreen(void)
{
    VkImageCreateInfo ic = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    ic.imageType = VK_IMAGE_TYPE_2D;
    ic.format = VK_FORMAT_R8G8B8A8_UNORM;
    ic.extent = (VkExtent3D){ 16, 16, 1 };
    ic.mipLevels = ic.arrayLayers = 1;
    ic.samples = VK_SAMPLE_COUNT_1_BIT;
    ic.tiling = VK_IMAGE_TILING_OPTIMAL;
    ic.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkImage img = VK_NULL_HANDLE;
    t_check(vkCreateImage(dev, &ic, NULL, &img) == VK_SUCCESS, "vkCreateImage 16x16 RGBA8", 0);
    VkMemoryRequirements mr;
    vkGetImageMemoryRequirements(dev, img, &mr);
    VkMemoryAllocateInfo ma = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    ma.allocationSize = mr.size;
    ma.memoryTypeIndex = mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkDeviceMemory imem = VK_NULL_HANDLE;
    t_check(vkAllocateMemory(dev, &ma, NULL, &imem) == VK_SUCCESS && vkBindImageMemory(dev, img, imem, 0) == VK_SUCCESS,
            "image memory", 0);

    VkBufferCreateInfo bc = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bc.size = 16 * 16 * 4;
    bc.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkBuffer buf = VK_NULL_HANDLE;
    vkCreateBuffer(dev, &bc, NULL, &buf);
    vkGetBufferMemoryRequirements(dev, buf, &mr);
    ma.allocationSize = mr.size;
    ma.memoryTypeIndex = mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkDeviceMemory bmem = VK_NULL_HANDLE;
    t_check(vkAllocateMemory(dev, &ma, NULL, &bmem) == VK_SUCCESS && vkBindBufferMemory(dev, buf, bmem, 0) == VK_SUCCESS,
            "buffer in host-visible memory", 0);

    VkCommandBuffer cb = begin();
    barrier(cb, img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkClearColorValue magenta = { .float32 = { 1.0f, 0.0f, 1.0f, 1.0f } };
    VkImageSubresourceRange all = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    vkCmdClearColorImage(cb, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &magenta, 1, &all);
    barrier(cb, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy cp = { 0 };
    cp.imageSubresource = (VkImageSubresourceLayers){ VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    cp.imageExtent = (VkExtent3D){ 16, 16, 1 };
    vkCmdCopyImageToBuffer(cb, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1, &cp);
    vkCmdFillBuffer(cb, buf, 4 * 17, 4, 0x11223344u);           /* pixel (1,1): after the copy */
    t_check(finish(cb, VK_NULL_HANDLE, VK_NULL_HANDLE) == VK_SUCCESS, "vkQueueSubmit, vkQueueWaitIdle", 0);

    const unsigned char *px = NULL;
    t_check(vkMapMemory(dev, bmem, 0, VK_WHOLE_SIZE, 0, (void **)&px) == VK_SUCCESS && px, "vkMapMemory", 0);
    if (px) {
        t_check(px[0] == 255 && px[1] == 0 && px[2] == 255 && px[3] == 255 && px[4 * 255] == 255,
                "vkCmdClearColorImage magenta, copied to the buffer", px[1]);
        t_check(*(const uint32_t *)(px + 4 * 17) == 0x11223344u, "vkCmdFillBuffer: a 32-bit word", *(const uint32_t *)(px + 4 * 17));
        vkUnmapMemory(dev, bmem);
    }
    vkDestroyBuffer(dev, buf, NULL);
    vkFreeMemory(dev, bmem, NULL);
    vkDestroyImage(dev, img, NULL);
    vkFreeMemory(dev, imem, NULL);
}

/* ---- a swapchain on a window */
static VkSurfaceKHR surface;
static VkSwapchainKHR swapchain;
static VkSemaphore acquired, drawn;

static VkSwapchainKHR make_swapchain(VkExtent2D ext, VkSwapchainKHR old, uint32_t *nimages)
{
    VkSurfaceCapabilitiesKHR caps;
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(pd, surface, &caps);
    VkSwapchainCreateInfoKHR sc = { VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR };
    sc.surface = surface;
    sc.minImageCount = caps.minImageCount < 2 ? 2 : caps.minImageCount;
    if (caps.maxImageCount && sc.minImageCount > caps.maxImageCount) sc.minImageCount = caps.maxImageCount;
    sc.imageFormat = VK_FORMAT_B8G8R8A8_UNORM;
    sc.imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    sc.imageExtent = ext;
    sc.imageArrayLayers = 1;
    sc.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    sc.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    sc.preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    sc.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    sc.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    sc.clipped = VK_TRUE;
    sc.oldSwapchain = old;
    VkSwapchainKHR s = VK_NULL_HANDLE;
    if (vkCreateSwapchainKHR(dev, &sc, NULL, &s) != VK_SUCCESS) return VK_NULL_HANDLE;
    *nimages = 0;
    vkGetSwapchainImagesKHR(dev, s, nimages, NULL);
    return s;
}

/* acquire, clear, present: the result of the first call that is not VK_SUCCESS */
static VkResult frame(float r, float g, float b)
{
    uint32_t idx = 0;
    VkResult res = vkAcquireNextImageKHR(dev, swapchain, 2000000000ull, acquired, VK_NULL_HANDLE, &idx);
    if (res != VK_SUCCESS) return res;
    VkImage images[8];
    uint32_t n = 8;
    vkGetSwapchainImagesKHR(dev, swapchain, &n, images);
    VkCommandBuffer cb = begin();
    barrier(cb, images[idx], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkClearColorValue c = { .float32 = { r, g, b, 1.0f } };
    VkImageSubresourceRange all = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    vkCmdClearColorImage(cb, images[idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &c, 1, &all);
    barrier(cb, images[idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    res = finish(cb, acquired, drawn);
    if (res != VK_SUCCESS) return res;
    VkPresentInfoKHR pi = { VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &drawn;
    pi.swapchainCount = 1;
    pi.pSwapchains = &swapchain;
    pi.pImageIndices = &idx;
    res = vkQueuePresentKHR(queue, &pi);
    vkQueueWaitIdle(queue);
    return res;
}

static void pump(void)
{
    MSG m;
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
}

static void window(void)
{
    WNDCLASSW wc = { 0 };
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"WbVk";
    RegisterClassW(&wc);
    RECT rc = { 0, 0, 200, 150 };
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
    HWND hwnd = CreateWindowExW(0, L"WbVk", L"vk", WS_OVERLAPPEDWINDOW, 100, 100, rc.right - rc.left, rc.bottom - rc.top,
                                NULL, NULL, wc.hInstance, NULL);
    t_check(hwnd != NULL, "CreateWindowExW 200x150 client", GetLastError());

    t_check(vkGetPhysicalDeviceWin32PresentationSupportKHR(pd, qfi) == VK_TRUE,
            "vkGetPhysicalDeviceWin32PresentationSupportKHR", 0);
    VkWin32SurfaceCreateInfoKHR si = { VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR };
    si.hinstance = wc.hInstance;
    si.hwnd = hwnd;
    t_check(vkCreateWin32SurfaceKHR(inst, &si, NULL, &surface) == VK_SUCCESS && surface,
            "vkCreateWin32SurfaceKHR (window not shown yet)", 0);
    ShowWindow(hwnd, SW_SHOW);
    pump();
    VkBool32 sup = VK_FALSE;
    vkGetPhysicalDeviceSurfaceSupportKHR(pd, qfi, surface, &sup);
    t_check(sup == VK_TRUE, "vkGetPhysicalDeviceSurfaceSupportKHR", sup);

    VkSurfaceCapabilitiesKHR caps;
    t_check(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(pd, surface, &caps) == VK_SUCCESS,
            "vkGetPhysicalDeviceSurfaceCapabilitiesKHR", 0);
    t_check(caps.currentExtent.width == 200 && caps.currentExtent.height == 150,
            "currentExtent: the client size", caps.currentExtent.width);
    t_check(caps.minImageExtent.width <= 200 && caps.maxImageExtent.width >= 200 && caps.minImageCount >= 1,
            "image extent range, minImageCount", caps.minImageCount);
    t_check((caps.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) &&
            (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR),
            "usage: color attachment; composite alpha: opaque", caps.supportedUsageFlags);

    uint32_t nf = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(pd, surface, &nf, NULL);
    VkSurfaceFormatKHR fmts[64];
    if (nf > 64) nf = 64;
    vkGetPhysicalDeviceSurfaceFormatsKHR(pd, surface, &nf, fmts);
    int bgra = 0;
    for (uint32_t i = 0; i < nf; i++)
        if (fmts[i].format == VK_FORMAT_B8G8R8A8_UNORM && fmts[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) bgra = 1;
    t_check(bgra, "surface formats: B8G8R8A8_UNORM, sRGB nonlinear", nf);
    uint32_t nm = 0;
    VkPresentModeKHR modes[16];
    vkGetPhysicalDeviceSurfacePresentModesKHR(pd, surface, &nm, NULL);
    if (nm > 16) nm = 16;
    vkGetPhysicalDeviceSurfacePresentModesKHR(pd, surface, &nm, modes);
    int fifo = 0;
    for (uint32_t i = 0; i < nm; i++) if (modes[i] == VK_PRESENT_MODE_FIFO_KHR) fifo = 1;
    t_check(fifo, "present modes: FIFO", nm);

    VkSemaphoreCreateInfo sci = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    vkCreateSemaphore(dev, &sci, NULL, &acquired);
    vkCreateSemaphore(dev, &sci, NULL, &drawn);
    uint32_t nimg = 0;
    swapchain = make_swapchain(caps.currentExtent, VK_NULL_HANDLE, &nimg);
    t_check(swapchain != VK_NULL_HANDLE && nimg >= 2 && nimg <= 8, "vkCreateSwapchainKHR 200x150 FIFO, images", nimg);
    VkResult r = frame(0.0f, 0.0f, 1.0f);
    t_check(r == VK_SUCCESS, "acquire, clear, vkQueuePresentKHR", (unsigned long long)(int64_t)r);
    t_check(frame(0.0f, 1.0f, 0.0f) == VK_SUCCESS, "a second frame", 0);

    /* the window grows: the program finds out at acquire or present, then from the capabilities */
    SetWindowPos(hwnd, NULL, 0, 0, 300 + (rc.right - rc.left - 200), 200 + (rc.bottom - rc.top - 150),
                 SWP_NOMOVE | SWP_NOZORDER);
    pump();
    r = frame(1.0f, 0.0f, 0.0f);
    t_check(r == VK_SUBOPTIMAL_KHR || r == VK_ERROR_OUT_OF_DATE_KHR,
            "after a resize: VK_SUBOPTIMAL_KHR or VK_ERROR_OUT_OF_DATE_KHR", (unsigned long long)(int64_t)r);
    vkDeviceWaitIdle(dev);
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(pd, surface, &caps);
    t_check(caps.currentExtent.width == 300 && caps.currentExtent.height == 200,
            "currentExtent: the new client size", caps.currentExtent.width);
    /* a fresh semaphore: the stale frame may have left 'acquired' signaled */
    vkDestroySemaphore(dev, acquired, NULL);
    vkCreateSemaphore(dev, &sci, NULL, &acquired);
    VkSwapchainKHR next = make_swapchain(caps.currentExtent, swapchain, &nimg);
    t_check(next != VK_NULL_HANDLE, "vkCreateSwapchainKHR 300x200 with oldSwapchain", nimg);
    vkDestroySwapchainKHR(dev, swapchain, NULL);
    swapchain = next;
    t_check(frame(1.0f, 1.0f, 0.0f) == VK_SUCCESS, "present on the new swapchain", 0);

    vkDeviceWaitIdle(dev);
    vkDestroySwapchainKHR(dev, swapchain, NULL);
    vkDestroySemaphore(dev, acquired, NULL);
    vkDestroySemaphore(dev, drawn, NULL);
    vkDestroySurfaceKHR(inst, surface, NULL);
    DestroyWindow(hwnd);
}

void start(void)
{
    uint32_t ver = 0;
    t_check(vkEnumerateInstanceVersion(&ver) == VK_SUCCESS && ver >= VK_API_VERSION_1_1,
            "vkEnumerateInstanceVersion: 1.1 or later", 0);

    uint32_t n = 0;
    static VkExtensionProperties ext[512];
    vkEnumerateInstanceExtensionProperties(NULL, &n, NULL);
    t_check(n > 0 && n <= 512, "vkEnumerateInstanceExtensionProperties: count", 0);
    if (n > 512) n = 512;
    t_check(vkEnumerateInstanceExtensionProperties(NULL, &n, ext) == VK_SUCCESS, "vkEnumerateInstanceExtensionProperties", 0);
    t_check(has_ext(ext, n, "VK_KHR_surface") && has_ext(ext, n, "VK_KHR_win32_surface"),
            "instance extensions: VK_KHR_surface, VK_KHR_win32_surface", 0);
    t_check(!has_ext(ext, n, "VK_KHR_wayland_surface") && !has_ext(ext, n, "VK_KHR_xlib_surface") &&
            !has_ext(ext, n, "VK_EXT_headless_surface"),
            "no other platform's surfaces", 0);
    uint32_t one = 1;
    t_check(vkEnumerateInstanceExtensionProperties(NULL, &one, ext) == VK_INCOMPLETE && one == 1,
            "a short array: VK_INCOMPLETE", one);

    HMODULE vk1 = GetModuleHandleW(L"vulkan-1.dll");
    t_check(vk1 && vkGetInstanceProcAddr(NULL, "vkCreateInstance") == (PFN_vkVoidFunction)GetProcAddress(vk1, "vkCreateInstance"),
            "vkGetInstanceProcAddr(NULL, vkCreateInstance): the export", 0);
    t_check(vkGetInstanceProcAddr(NULL, "vkCreateDevice") == NULL, "vkGetInstanceProcAddr(NULL, vkCreateDevice): NULL", 0);

    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO };
    app.pApplicationName = "vk_basic";
    app.apiVersion = VK_API_VERSION_1_1;
    const char *iexts[] = { "VK_KHR_surface", "VK_KHR_win32_surface" };
    VkInstanceCreateInfo ic = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    ic.pApplicationInfo = &app;
    ic.enabledExtensionCount = 2;
    ic.ppEnabledExtensionNames = iexts;
    t_check(vkCreateInstance(&ic, NULL, &inst) == VK_SUCCESS && inst, "vkCreateInstance with the surface extensions", 0);
    const char *bad[] = { "VK_KHR_no_such_extension_wb" };
    VkInstance inst2 = VK_NULL_HANDLE;
    ic.enabledExtensionCount = 1;
    ic.ppEnabledExtensionNames = bad;
    t_check(vkCreateInstance(&ic, NULL, &inst2) == VK_ERROR_EXTENSION_NOT_PRESENT,
            "vkCreateInstance with an unknown extension: VK_ERROR_EXTENSION_NOT_PRESENT", 0);

    t_check(vkGetInstanceProcAddr(inst, "vkCreateWin32SurfaceKHR") != NULL &&
            vkGetInstanceProcAddr(inst, "vkGetPhysicalDeviceProperties2") != NULL,
            "vkGetInstanceProcAddr(instance): win32 surface, 1.1 commands", 0);
    t_check(vkGetInstanceProcAddr(inst, "vkCreateWaylandSurfaceKHR") == NULL &&
            vkGetInstanceProcAddr(inst, "vkNoSuchFunctionWB") == NULL,
            "vkGetInstanceProcAddr: another platform, unknown: NULL", 0);

    uint32_t npd = 0;
    t_check(vkEnumeratePhysicalDevices(inst, &npd, NULL) == VK_SUCCESS && npd >= 1, "vkEnumeratePhysicalDevices", npd);
    VkPhysicalDevice pds[8];
    if (npd > 8) npd = 8;
    vkEnumeratePhysicalDevices(inst, &npd, pds);
    pd = pds[0];
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(pd, &props);
    t_check(props.apiVersion >= VK_API_VERSION_1_1 && props.deviceName[0], "vkGetPhysicalDeviceProperties", 0);
    VkPhysicalDeviceIDProperties idp = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES };
    VkPhysicalDeviceProperties2 p2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
    p2.pNext = &idp;
    vkGetPhysicalDeviceProperties2(pd, &p2);
    t_check(p2.properties.vendorID == props.vendorID, "vkGetPhysicalDeviceProperties2 with a pNext chain", 0);

    n = 512;
    vkEnumerateDeviceExtensionProperties(pd, NULL, &n, ext);
    t_check(has_ext(ext, n, "VK_KHR_swapchain"), "device extensions: VK_KHR_swapchain", n);
    t_check(!has_ext(ext, n, "VK_KHR_external_memory_fd") && !has_ext(ext, n, "VK_EXT_physical_device_drm"),
            "no Linux-only device extensions", 0);

    uint32_t nq = 0;
    VkQueueFamilyProperties qf[16];
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, NULL);
    if (nq > 16) nq = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qf);
    qfi = ~0u;
    for (uint32_t i = 0; i < nq && qfi == ~0u; i++) if (qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) qfi = i;
    t_check(qfi != ~0u, "a graphics queue family", nq);

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qc = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
    qc.queueFamilyIndex = qfi;
    qc.queueCount = 1;
    qc.pQueuePriorities = &prio;
    const char *dexts[] = { "VK_KHR_swapchain" };
    VkDeviceCreateInfo dc = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
    dc.queueCreateInfoCount = 1;
    dc.pQueueCreateInfos = &qc;
    dc.enabledExtensionCount = 1;
    dc.ppEnabledExtensionNames = dexts;
    t_check(vkCreateDevice(pd, &dc, NULL, &dev) == VK_SUCCESS && dev, "vkCreateDevice with VK_KHR_swapchain", 0);
    vkGetDeviceQueue(dev, qfi, 0, &queue);
    t_check(queue != VK_NULL_HANDLE, "vkGetDeviceQueue", 0);
    t_check(vkGetDeviceProcAddr(dev, "vkCmdDraw") != NULL && vkGetDeviceProcAddr(dev, "vkQueuePresentKHR") != NULL,
            "vkGetDeviceProcAddr: vkCmdDraw, vkQueuePresentKHR", 0);
    t_check(vkGetDeviceProcAddr(dev, "vkCreateInstance") == NULL, "vkGetDeviceProcAddr(vkCreateInstance): NULL", 0);

    VkCommandPoolCreateInfo pc = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    pc.queueFamilyIndex = qfi;
    pc.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    t_check(vkCreateCommandPool(dev, &pc, NULL, &pool) == VK_SUCCESS, "vkCreateCommandPool", 0);

    offscreen();
    window();

    vkDestroyCommandPool(dev, pool, NULL);
    vkDestroyDevice(dev, NULL);
    vkDestroyInstance(inst, NULL);
    t_check(1, "vkDestroyDevice, vkDestroyInstance", 0);
    ExitProcess(t_failures ? 1 : 0);
}
