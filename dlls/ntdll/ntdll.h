/* ntdll.h - internal header of WinBridge ntdll.dll (PE side).
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef WB_NTDLL_INTERNAL_H
#define WB_NTDLL_INTERNAL_H

#define NTDLL_API   /* we define these exports */
#include "wb/ntdllapi.h"

/* ---- TEB / PEB access ---- */
static inline uint8_t *nt_teb(void)
{
    uint8_t *t;
    __asm__ volatile("mov %%gs:0x30, %0" : "=r"(t));
    return t;
}
static inline uint8_t *nt_peb(void) { return *(uint8_t **)(nt_teb() + 0x60); }
static inline uint32_t nt_tid(void) { return (uint32_t)*(uint64_t *)(nt_teb() + 0x48); }
static inline HANDLE   nt_process_heap(void) { return *(HANDLE *)(nt_peb() + PEB_PROCESS_HEAP_OFF); }
static inline uint8_t *nt_params(void) { return *(uint8_t **)(nt_peb() + PEB_PROCESS_PARAMETERS); }

/* ---- host configuration (filled by the winbridge launcher at boot) ---- */
typedef struct {
    uint32_t version;
    uint32_t flags;
} wb_config;
#define WB_CFG_DEBUG          0x1
#define WB_CFG_ALLOW_MISSING  0x2
extern wb_config __wb_config;

/* ---- rtl.c ---- */
void   *memcpy(void *d, const void *s, size_t n);
void   *memmove(void *d, const void *s, size_t n);
void   *memset(void *d, int c, size_t n);
int     memcmp(const void *a, const void *b, size_t n);
size_t  strlen(const char *s);
int     strcmp(const char *a, const char *b);
size_t  wcslen(const WCHAR *s);
int     wb_wcsicmp(const WCHAR *a, const WCHAR *b);
WCHAR   wb_towlower(WCHAR c);
void    wb_dbg(const char *fmt, ...);      /* to the process stderr handle */

/* ---- heap.c ---- */
void   *wb_alloc(SIZE_T n);                /* process heap, zeroed */
void    wb_free(void *p);

/* ---- ldr.c ---- */
extern RTL_CRITICAL_SECTION wb_loader_lock;
NTSTATUS wb_ldr_init_process(void);        /* map imports + run initializers */
void    *wb_ldr_exe_entry(void);
void     wb_ldr_thread_attach(void);
void     wb_ldr_thread_detach(void);
void     wb_ldr_process_detach(void);
NTSTATUS wb_tls_alloc_thread(void);
void     wb_tls_free_thread(void);

#endif
