/* vkinfo.h - Vulkan through NtWbUnixCall (phase 8a)
 *
 *   WB_UNIX_VK     vulkan-1's thunks: func = command number in spec/vk.spec,
 *                  params = 64-bit argument slots, the result in the slot
 *                  after the last argument. Straight to the driver
 *                  (winbridge-gui.so, src/gui/vulkan.c). func WB_VK_OP_PROC:
 *                  does the host have a command (vkGet*ProcAddr).
 *   WB_UNIX_VKWSI  the window-system commands (surfaces, swapchains,
 *                  present), same slots: the host (win_vk.c) knows the
 *                  windows and uses WB_UNIX_VK and WB_UNIX_VKDRV.
 *   WB_UNIX_VKDRV  host -> driver only: native surfaces for windows.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef WB_VKINFO_H
#define WB_VKINFO_H

#include <stdint.h>

#define WB_VK_OP_PROC 0x10000

typedef struct {
    void       *handle;        /* VkInstance or VkDevice (NULL: global) */
    const char *name;
    int32_t     device;        /* vkGetDeviceProcAddr */
    int32_t     found;         /* out */
} wb_vk_proc_query;

/* ---- WB_UNIX_VKDRV (host -> driver) ---- */
enum {
    WB_VKDRV_CREATE_SURFACE = 1,   /* wb_vkdrv_surface: instance, parent, place in; surface, sub out */
    WB_VKDRV_DESTROY_SURFACE,      /* wb_vkdrv_surface: instance, surface, sub */
    WB_VKDRV_PLACE,                /* wb_vkdrv_surface: sub, parent, place */
    WB_VKDRV_COMMIT_PARENT,        /* wb_vkdrv_surface: sub, pw, ph */
    WB_VKDRV_PRESENT_SUPPORT,      /* wb_vkdrv_support */
};

typedef struct {
    void    *instance;             /* VkInstance */
    void    *parent;               /* the top-level's driver surface (NULL: not on screen) */
    int32_t  x, y, w, h;           /* the window in the top-level's pixels */
    int32_t  scale120, pw, ph;     /* the top-level's scale and client size */
    uint64_t surface;              /* VkSurfaceKHR */
    void    *sub;                  /* the driver's subsurface (NULL: headless) */
    int32_t  result;               /* VkResult */
    int32_t  bw, bh;               /* PLACE: the size of the images the next present shows (0: unknown) */
} wb_vkdrv_surface;

typedef struct {
    void    *pdev;                 /* VkPhysicalDevice */
    uint32_t qfi;
    uint32_t supported;            /* out */
} wb_vkdrv_support;

#endif
