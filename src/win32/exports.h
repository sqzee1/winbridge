/* exports.h - built-in Win32 DLL export tables. */
#ifndef WB_EXPORTS_H
#define WB_EXPORTS_H

#include <stdint.h>

/* Windows x64 calling convention for every function a PE image may call. */
#define WINAPI __attribute__((ms_abi))

typedef struct {
    const char *name;
    void       *fn;
} wb_export;

typedef struct {
    const char      *dll;      /* lowercase, with .dll */
    const wb_export *exports;  /* NULL-terminated */
} wb_builtin;

void *wb_resolve(const char *dll, const char *name);
void *wb_resolve_ordinal(const char *dll, uint16_t ordinal);
void *wb_unimplemented_stub(void);

extern const wb_export wb_kernel32_exports[];

#endif
