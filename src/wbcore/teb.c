/* teb.c - PEB, process parameters and per-thread TEBs.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define _GNU_SOURCE
#include "wbcore.h"
#include "teb.h"

#include <asm/prctl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

static __thread uint8_t *cur_teb;
static uint8_t *the_peb;
static uint8_t *the_params;   /* RTL_USER_PROCESS_PARAMETERS */

#define PUT64(p, off, v) (*(uint64_t *)((p) + (off)) = (uint64_t)(v))

static void *alloc_page(size_t n)
{
    void *p = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return p == MAP_FAILED ? NULL : p;
}

int wb_peb_init(void *image_base)
{
    the_peb = alloc_page(0x1000);
    the_params = alloc_page(0x1000);
    if (!the_peb || !the_params) return -1;

    PUT64(the_peb, PEB_IMAGE_BASE, image_base);
    PUT64(the_peb, PEB_PROCESS_PARAMETERS, the_params);

    /* standard handles: fd-backed File objects, exactly where kernel32
     * GetStdHandle looks for them on Windows */
    static const unsigned off[3] = { PARAMS_STANDARD_INPUT, PARAMS_STANDARD_OUTPUT, PARAMS_STANDARD_ERROR };
    for (int fd = 0; fd < 3; fd++) {
        HANDLE h;
        if (NT_SUCCESS(wb_file_from_fd(fd, 0, &h)))
            PUT64(the_params, off[fd], h);
    }
    *(uint32_t *)(the_params + 0) = 0x1000; /* MaximumLength */
    *(uint32_t *)(the_params + 4) = 0x1000; /* Length */
    return 0;
}

void *wb_teb_create(void)
{
    uint8_t *teb = alloc_page(TEB_SIZE);
    if (!teb) return NULL;

    pthread_attr_t attr;
    void *stk = NULL;
    size_t stksz = 0;
    if (pthread_getattr_np(pthread_self(), &attr) == 0) {
        pthread_attr_getstack(&attr, &stk, &stksz);
        pthread_attr_destroy(&attr);
    }

    PUT64(teb, TEB_STACK_BASE, (uint8_t *)stk + stksz);   /* high end */
    PUT64(teb, TEB_STACK_LIMIT, stk);                     /* low end */
    PUT64(teb, TEB_SELF, teb);
    PUT64(teb, TEB_CLIENT_PID, getpid());
    PUT64(teb, TEB_CLIENT_TID, syscall(SYS_gettid));
    PUT64(teb, TEB_PEB, the_peb);

    if (syscall(SYS_arch_prctl, ARCH_SET_GS, teb) != 0) {
        perror("winbridge: arch_prctl(ARCH_SET_GS)");
        munmap(teb, TEB_SIZE);
        return NULL;
    }
    cur_teb = teb;
    return teb;
}

void *wb_teb(void) { return cur_teb; }
void *wb_peb(void) { return the_peb; }
