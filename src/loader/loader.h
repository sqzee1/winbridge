/* loader.h - host-side PE loader (bootstrap).
 * Maps the exe and WinBridge's PE DLLs, resolves imports through export
 * tables. Phase 3 moves DLL loading into ntdll (LdrLoadDll); this stays as
 * the bootstrap that maps ntdll and the exe.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef WB_LOADER_H
#define WB_LOADER_H

#include <stddef.h>
#include <stdint.h>

typedef struct wb_module {
    char      name[64];       /* lowercase, e.g. "ntdll.dll" */
    char      path[512];
    uint8_t  *base;
    size_t    size;           /* SizeOfImage */
    uint64_t  pref_base;      /* ImageBase from the headers */
    void     *entry;          /* absolute entry point, NULL if none */
    uint64_t  stack_reserve;
    uint32_t  nt_offset;      /* e_lfanew: NT headers at base + nt_offset */
    int       is_exe;
    struct wb_module *next;
} wb_module;

/* Load the program. Imports are resolved, loading WinBridge PE DLLs on
 * demand. Returns NULL (after printing why) on failure. */
wb_module *wb_load_exe(const char *path);

/* Load a WinBridge PE DLL by name ("ntdll.dll") from the builtin directory. */
wb_module *wb_load_dll(const char *name);

wb_module *wb_find_module(const char *name);

/* Export lookup: by name, or by ordinal when name is NULL. Follows forwarders. */
void *wb_module_export(wb_module *m, const char *name, uint32_t ordinal);

#endif
