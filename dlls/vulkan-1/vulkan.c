/* vulkan.c - vulkan-1.dll, the Vulkan loader as a Windows program sees it
 * (phase 8a).
 *
 * Every command is a generated thunk (vk_thunks.c, tools/gen_vk.py from
 * spec/vk.spec) that reaches the host's Vulkan driver through NtWbUnixCall;
 * the window-system ones (VK_KHR_win32_surface, swapchains, present) go to
 * the host's window manager first (src/wbcore/win_vk.c). Here: the two
 * functions that hand out the others.
 *
 *   vkGetInstanceProcAddr  global commands with no instance; with one, the
 *                          commands the driver has (core up to 1.3 and the
 *                          extensions a Windows driver could show).
 *   vkGetDeviceProcAddr    device-level commands the device has.
 *
 * No layers, no ICD list: there is one driver, the host's.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "wb/minidll.h"
#include "wb/vkinfo.h"
#include "vkthunk.h"

typedef void (*PFN_vkVoidFunction)(void);

static int cstrcmp(const char *a, const char *b)
{
    while (*a && *a == *b) a++, b++;
    return (unsigned char)*a - (unsigned char)*b;
}

static const wb_vk_proc *lookup(const char *name)
{
    unsigned lo = 0, hi = wb_vk_nprocs;
    while (lo < hi) {
        unsigned mid = (lo + hi) / 2;
        int c = cstrcmp(name, wb_vk_procs[mid].name);
        if (!c) return &wb_vk_procs[mid];
        if (c < 0) hi = mid; else lo = mid + 1;
    }
    return NULL;
}

static int host_has(void *handle, const char *name, int device)
{
    wb_vk_proc_query q = { handle, name, device, 0 };
    if (!NT_SUCCESS(NtWbUnixCall(WB_UNIX_VK, WB_VK_OP_PROC, &q))) return 0;
    return q.found;
}

EXPORT PFN_vkVoidFunction vkGetInstanceProcAddr(void *instance, const char *name)
{
    const wb_vk_proc *p = name ? lookup(name) : NULL;
    if (!p) return NULL;
    if (p->flags & WB_VKP_GLOBAL) return (PFN_vkVoidFunction)p->fn;
    if (!instance) return NULL;
    if (p->flags & WB_VKP_PE) return (PFN_vkVoidFunction)p->fn;
    return host_has(instance, name, 0) ? (PFN_vkVoidFunction)p->fn : NULL;
}

EXPORT PFN_vkVoidFunction vkGetDeviceProcAddr(void *device, const char *name)
{
    const wb_vk_proc *p = name ? lookup(name) : NULL;
    if (!p || !device || (p->flags & (WB_VKP_GLOBAL | WB_VKP_INST))) return NULL;
    if (p->flags & WB_VKP_PE) return (PFN_vkVoidFunction)p->fn;
    return host_has(device, name, 1) ? (PFN_vkVoidFunction)p->fn : NULL;
}
