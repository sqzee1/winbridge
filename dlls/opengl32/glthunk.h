/* glthunk.h - what the generated GL thunks (gl_thunks.c, tools/gen_gl.py)
 * need: the call into the host and the name table for wglGetProcAddress.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef WB_GLTHUNK_H
#define WB_GLTHUNK_H

#include "wb/ntdllapi.h"
#include "wb/glinfo.h"

#define GLAPI_WB __attribute__((used))

typedef struct { const char *name; void *fn; } wb_gl_proc;

extern const wb_gl_proc wb_gl_procs[];       /* sorted by name */
extern const unsigned wb_gl_nprocs;

/* arguments in s[0..n-1], the result comes back in s[n] */
static inline void wb_gl_call(unsigned id, uint64_t *s)
{
    NtWbUnixCall(WB_UNIX_GL, id, s);
}

#endif
