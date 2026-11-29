/* teb.h - Thread/Process Environment Block layout (x64 offsets).
 * Windows x64 code reaches its TEB through GS (gs:[0x30] = self).
 * glibc on x86-64 uses FS for its own TLS, so GS is free for us.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef WB_TEB_H
#define WB_TEB_H

#include <stdint.h>

#define TEB_EXCEPTION_LIST 0x00
#define TEB_STACK_BASE     0x08
#define TEB_STACK_LIMIT    0x10
#define TEB_SELF           0x30
#define TEB_CLIENT_PID     0x40
#define TEB_CLIENT_TID     0x48
#define TEB_TLS_POINTER    0x58
#define TEB_PEB            0x60
#define TEB_LAST_ERROR     0x68
#define TEB_SIZE           0x2000

#define PEB_BEING_DEBUGGED 0x02
#define PEB_IMAGE_BASE     0x10
#define PEB_PROCESS_HEAP   0x30

void *wb_teb(void);

static inline uint32_t wb_get_last_error(void)
{
    return *(volatile uint32_t *)((uint8_t *)wb_teb() + TEB_LAST_ERROR);
}

static inline void wb_set_last_error(uint32_t e)
{
    *(volatile uint32_t *)((uint8_t *)wb_teb() + TEB_LAST_ERROR) = e;
}

#endif
