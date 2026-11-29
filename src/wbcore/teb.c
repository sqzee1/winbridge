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

#define PARAMS_SIZE 0x10000

/* Append a UTF-8 string as UTF-16 into the params string pool and point
 * the UNICODE_STRING at params+field to it. */
static int put_ustr(size_t *pool, unsigned field, const char *utf8)
{
    WCHAR *dst = (WCHAR *)(the_params + *pool);
    size_t room = (PARAMS_SIZE - *pool) / 2;
    int n = wb_utf8_to_utf16(utf8, dst, room);
    if (n < 0) return -1;
    UNICODE_STRING *us = (UNICODE_STRING *)(the_params + field);
    us->Length = (USHORT)(n * 2);
    us->MaximumLength = (USHORT)(n * 2 + 2);
    us->Buffer = dst;
    *pool += ((size_t)n + 1) * 2;
    *pool = (*pool + 7) & ~(size_t)7;
    return 0;
}

int wb_peb_init(void *image_base, int argc, char **argv)
{
    the_peb = alloc_page(0x1000);
    the_params = alloc_page(PARAMS_SIZE);
    if (!the_peb || !the_params) return -1;

    /* ImagePathName, CommandLine, CurrentDirectory as Windows (Z:) paths */
    char buf[8192], dos[4096];
    size_t pool = 0x400;
    if (wb_unix_to_dos_path(argv[0], dos, sizeof dos) < 0 || put_ustr(&pool, PARAMS_IMAGE_PATH_NAME, dos) < 0)
        return -1;
    size_t o = (size_t)snprintf(buf, sizeof buf, "\"%s\"", dos);
    for (int i = 1; i < argc && o < sizeof buf; i++)
        o += (size_t)snprintf(buf + o, sizeof buf - o, strchr(argv[i], ' ') ? " \"%s\"" : " %s", argv[i]);
    if (o >= sizeof buf || put_ustr(&pool, PARAMS_COMMAND_LINE, buf) < 0) return -1;
    if (getcwd(buf, sizeof buf - 2) && wb_unix_to_dos_path(buf, dos, sizeof dos - 2) == 0) {
        strcat(dos, "\\");
        put_ustr(&pool, PARAMS_CURRENT_DIRECTORY, dos);
    }
    put_ustr(&pool, PARAMS_DLL_PATH, "");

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
    *(uint32_t *)(the_params + 0) = PARAMS_SIZE; /* MaximumLength */
    *(uint32_t *)(the_params + 4) = PARAMS_SIZE; /* Length */
    *(uint32_t *)(the_params + 8) = 1;           /* Flags: PROCESS_PARAMETERS_NORMALIZED */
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
