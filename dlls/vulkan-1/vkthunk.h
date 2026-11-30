/* vkthunk.h - what the generated Vulkan thunks (vk_thunks.c, tools/gen_vk.py)
 * need: the calls into the host and the command table for vkGet*ProcAddr.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef WB_VKTHUNK_H
#define WB_VKTHUNK_H

#include "wb/ntdllapi.h"
#include "wb/glinfo.h"

#define VKAPI_WB __attribute__((used))

/* flags, as tools/gen_vk.py writes them */
#define WB_VKP_GLOBAL 1
#define WB_VKP_INST   2
#define WB_VKP_MANUAL 4
#define WB_VKP_WSI    8
#define WB_VKP_PE     16

typedef struct { const char *name; void *fn; unsigned short id; unsigned char flags; } wb_vk_proc;

extern const wb_vk_proc wb_vk_procs[];       /* sorted by name */
extern const unsigned wb_vk_nprocs;

/* arguments in s[0..n-1], the result comes back in s[n] */
static inline void wb_vk_call(unsigned id, uint64_t *s)
{
    NtWbUnixCall(WB_UNIX_VK, id, s);
}

/* window-system commands: the host knows the windows */
static inline void wb_vk_wsi(unsigned id, uint64_t *s)
{
    NtWbUnixCall(WB_UNIX_VKWSI, id, s);
}

#endif
