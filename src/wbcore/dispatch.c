/* dispatch.c - service table lookup behind the gate.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "wbcore.h"
#include "ntsvc_table.h"   /* generated, included exactly once */

#include <stdio.h>
#include <stdlib.h>

int wb_trace;
__thread const uint64_t *wb_gate_regs;
static atomic_ulong stub_calls[WB_NTSVC_COUNT];

uint64_t wb_dispatch(uint32_t num, const uint64_t *regs, const uint64_t *stack);

uint64_t wb_dispatch(uint32_t num, const uint64_t *regs, const uint64_t *stack)
{
    if (num >= WB_NTSVC_COUNT) {
        if (wb_trace) fprintf(stderr, "[gate] invalid service %u\n", num);
        return (uint32_t)STATUS_INVALID_SYSTEM_SERVICE;
    }
    const wb_ntsvc *s = &wb_ntsvc_table[num];

    uint64_t a[WB_NTSVC_MAXARGS];
    for (unsigned i = 0; i < s->nargs; i++)
        a[i] = i < 4 ? regs[i] : stack[i - 4];

    if (s->stub) atomic_fetch_add(&stub_calls[num], 1);

    const uint64_t *prev = wb_gate_regs;
    wb_gate_regs = regs;
    NTSTATUS st = s->fn(a);
    wb_thread_service_exit();            /* SuspendThread while inside the service: park now */
    wb_gate_regs = prev;

    /* WB_TRACE=fail: only the calls that fail (error severity) */
    if ((wb_trace == 1 || (wb_trace == 2 && (uint32_t)st >= 0xC0000000u)) || (s->stub && getenv("WB_STUBS"))) {
        fprintf(stderr, "[gate %04x] %s(", wb_cur_thread ? wb_cur_thread->u.thread.tid : 0, s->name);
        for (unsigned i = 0; i < s->nargs; i++)
            fprintf(stderr, "%s0x%llx", i ? ", " : "", (unsigned long long)a[i]);
        fprintf(stderr, ") = 0x%08x%s\n", (uint32_t)st, s->stub ? " [stub]" : "");
    }
    return (uint32_t)st;
}

void wb_stats_dump(void)
{
    if (!getenv("WB_STUBS")) return;
    int any = 0;
    for (unsigned i = 0; i < WB_NTSVC_COUNT; i++) {
        unsigned long n = atomic_load(&stub_calls[i]);
        if (!n) continue;
        if (!any) fprintf(stderr, "winbridge: unimplemented services called:\n");
        fprintf(stderr, "  %8lu  %s\n", n, wb_ntsvc_table[i].name);
        any = 1;
    }
}
