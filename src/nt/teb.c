#define _GNU_SOURCE
#include "teb.h"

#include <asm/prctl.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

static __thread uint8_t *cur_teb;
static uint8_t *the_peb;

#define PUT64(p, off, v) (*(uint64_t *)((p) + (off)) = (uint64_t)(v))

int wb_teb_init(void *image_base)
{
    if (!the_peb) {
        the_peb = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (the_peb == MAP_FAILED) { the_peb = NULL; return -1; }
        PUT64(the_peb, PEB_IMAGE_BASE, image_base);
    }

    uint8_t *teb = mmap(NULL, 0x2000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (teb == MAP_FAILED) return -1;

    /* stack bounds of the current (host) thread */
    pthread_attr_t attr;
    void *stk = NULL;
    size_t stksz = 0;
    if (pthread_getattr_np(pthread_self(), &attr) == 0) {
        pthread_attr_getstack(&attr, &stk, &stksz);
        pthread_attr_destroy(&attr);
    }

    PUT64(teb, TEB_EXCEPTION_LIST, 0);
    PUT64(teb, TEB_STACK_BASE, (uint8_t *)stk + stksz); /* high end */
    PUT64(teb, TEB_STACK_LIMIT, stk);                   /* low end */
    PUT64(teb, TEB_SELF, teb);
    PUT64(teb, TEB_CLIENT_PID, getpid());
    PUT64(teb, TEB_CLIENT_TID, syscall(SYS_gettid));
    PUT64(teb, TEB_PEB, the_peb);

    if (syscall(SYS_arch_prctl, ARCH_SET_GS, teb) != 0) {
        perror("winbridge: arch_prctl(ARCH_SET_GS)");
        munmap(teb, 0x2000);
        return -1;
    }
    cur_teb = teb;
    return 0;
}

void *wb_teb(void) { return cur_teb; }
void *wb_peb(void) { return the_peb; }
