#include "exports.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static const wb_builtin modules[] = {
    { "kernel32.dll", wb_kernel32_exports },
    { NULL, NULL },
};

/* "KERNEL32.dll", "kernel32" and "api-ms-win-*" style names */
static int dll_match(const char *want, const char *have)
{
    size_t n = strlen(have) - 4; /* without ".dll" */
    if (strncasecmp(want, have, n) != 0) return 0;
    return want[n] == '\0' || strcasecmp(want + n, ".dll") == 0;
}

void *wb_resolve(const char *dll, const char *name)
{
    for (const wb_builtin *m = modules; m->dll; m++) {
        if (!dll_match(dll, m->dll)) continue;
        for (const wb_export *e = m->exports; e->name; e++)
            if (strcmp(e->name, name) == 0) return e->fn;
    }
    return NULL;
}

void *wb_resolve_ordinal(const char *dll, uint16_t ordinal)
{
    (void)dll; (void)ordinal;
    return NULL; /* no ordinal tables yet */
}

static WINAPI void unimplemented(void)
{
    fprintf(stderr, "winbridge: called an unimplemented import (see load warnings)\n");
    abort();
}

void *wb_unimplemented_stub(void)
{
    return (void *)unimplemented;
}
