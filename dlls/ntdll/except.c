/* except.c - structured exception handling: dispatch, raise, unwind.
 *
 *   hardware fault -> host -> KiUserExceptionDispatcher -> wb_dispatch_exception
 *   RaiseException -> RtlRaiseException
 * both end in RtlDispatchException: vectored handlers, then a walk of the
 * stack frames calling language handlers (__C_specific_handler,
 * __gxx_personality_seh0, __CxxFrameHandler*) found in .xdata.
 * A handler that accepts the exception calls RtlUnwindEx, which runs the
 * termination handlers of the frames in between and resumes at the target.
 *
 * Not yet: nested/collided unwind handling, vectored continue handlers,
 * STATUS_LONGJUMP unwinds, frame consolidation with a proper fake frame
 * (MSVC C++ rethrow from a catch block: validated with real apps later).
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "ntdll.h"
#include "wb/context.h"

#define STATUS_UNWIND              0xC0000027u
#define STATUS_BAD_STACK           0xC0000028u
#define STATUS_INVALID_UNWIND_TARGET 0xC0000029u

PRUNTIME_FUNCTION RtlLookupFunctionEntry(uint64_t pc, uint64_t *base, PUNWIND_HISTORY_TABLE history);
PVOID RtlVirtualUnwind(uint32_t type, uint64_t base, uint64_t pc, PRUNTIME_FUNCTION func, PCONTEXT ctx,
                       PVOID *handler_data, uint64_t *establisher, PKNONVOLATILE_CONTEXT_POINTERS ptrs);
void RtlCaptureContext(PCONTEXT ctx);
__attribute__((noreturn)) void RtlRestoreContext(PCONTEXT ctx, PEXCEPTION_RECORD rec);
void RtlRaiseException(PEXCEPTION_RECORD rec);

extern uint8_t KiUserExceptionDispatcher[], wb_ki_user_exception_dispatcher_end[];

/* ---------------- vectored handlers ---------------- */

typedef LONG (*vectored_fn)(PEXCEPTION_POINTERS);
typedef struct veh { struct veh *next; vectored_fn fn; } veh;

static veh *veh_list;
static RTL_CRITICAL_SECTION veh_lock;
static volatile LONG veh_lock_ready;

static void veh_lock_init(void)
{
    LONG expected = 0;
    if (__atomic_compare_exchange_n(&veh_lock_ready, &expected, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        RtlInitializeCriticalSection(&veh_lock);
        __atomic_store_n(&veh_lock_ready, 2, __ATOMIC_RELEASE);
    }
    while (__atomic_load_n(&veh_lock_ready, __ATOMIC_ACQUIRE) != 2) NtYieldExecution();
}

PVOID RtlAddVectoredExceptionHandler(ULONG first, PVOID handler)
{
    veh_lock_init();
    veh *v = wb_alloc(sizeof *v);
    if (!v) return NULL;
    v->fn = (vectored_fn)handler;
    RtlEnterCriticalSection(&veh_lock);
    if (first || !veh_list) {
        v->next = veh_list;
        veh_list = v;
    } else {
        veh *p = veh_list;
        while (p->next) p = p->next;
        p->next = v;
    }
    RtlLeaveCriticalSection(&veh_lock);
    return v;
}

ULONG RtlRemoveVectoredExceptionHandler(PVOID cookie)
{
    veh_lock_init();
    RtlEnterCriticalSection(&veh_lock);
    for (veh **p = &veh_list; *p; p = &(*p)->next) {
        if (*p == cookie) {
            veh *v = *p;
            *p = v->next;
            RtlLeaveCriticalSection(&veh_lock);
            wb_free(v);
            return 1;
        }
    }
    RtlLeaveCriticalSection(&veh_lock);
    return 0;
}

void wb_backtrace(PCONTEXT ctx);

static LONG call_vectored(PEXCEPTION_RECORD rec, PCONTEXT ctx)
{
    if (__atomic_load_n(&veh_lock_ready, __ATOMIC_ACQUIRE) != 2) return EXCEPTION_CONTINUE_SEARCH;
    vectored_fn fns[32];
    int n = 0;
    RtlEnterCriticalSection(&veh_lock);
    for (veh *v = veh_list; v && n < 32; v = v->next) fns[n++] = v->fn;
    RtlLeaveCriticalSection(&veh_lock);   /* handlers run without the lock */

    /* WB_DEBUG: exceptions the program's vectored handlers see first. Crash
     * reporters (crashpad) end the process from here, so the unhandled
     * report never comes. C++ throws, thread names and debug strings are
     * normal and stay quiet. */
    if ((__wb_config.flags & WB_CFG_DEBUG) && n) {
        static volatile LONG shown;
        uint32_t c = (uint32_t)rec->ExceptionCode;
        if (c != 0xE06D7363u && c != 0x406D1388u && c != 0x40010006u && c != 0x4001000Au &&
            __atomic_add_fetch(&shown, 1, __ATOMIC_ACQ_REL) <= 40) {
            wb_dbg("ntdll: first-chance exception 0x%x at %p (thread %u)", c, rec->ExceptionAddress, nt_tid());
            if (c == 0xC0000005u && rec->NumberParameters >= 2)
                wb_dbg(": %s at address %p", rec->ExceptionInformation[0] == 1 ? "write" :
                       rec->ExceptionInformation[0] == 8 ? "execute" : "read", (void *)rec->ExceptionInformation[1]);
            wb_dbg("\n");
            wb_backtrace(ctx);
        }
    }

    EXCEPTION_POINTERS ptrs = { rec, ctx };
    for (int i = 0; i < n; i++)
        if (fns[i](&ptrs) == EXCEPTION_CONTINUE_EXECUTION) return EXCEPTION_CONTINUE_EXECUTION;
    return EXCEPTION_CONTINUE_SEARCH;
}

/* ---------------- frame walking ---------------- */

static int in_ki_dispatcher(uint64_t pc)
{
    return pc >= (uint64_t)(uintptr_t)KiUserExceptionDispatcher &&
           pc < (uint64_t)(uintptr_t)wb_ki_user_exception_dispatcher_end + 1;
}

static void stack_bounds(uint64_t *low, uint64_t *high)
{
    *high = *(uint64_t *)(nt_teb() + 0x08);
    *low  = *(uint64_t *)(nt_teb() + 0x10);
}

/* Unwind one frame of `c`. Returns the language handler (if `type`
 * matches) and fills the dispatcher fields. The frame of
 * KiUserExceptionDispatcher continues at the faulting context it saved. */
static PEXCEPTION_ROUTINE unwind_frame(uint32_t type, PCONTEXT c, PDISPATCHER_CONTEXT dc)
{
    uint64_t base = 0;
    dc->ControlPc = c->Rip;
    dc->LanguageHandler = NULL;
    dc->HandlerData = NULL;

    if (in_ki_dispatcher(c->Rip)) {
        /* call wb_dispatch_exception happened with rsp = frame - 0x20 */
        uint64_t frame_rsp = c->Rsp + 0x20;
        dc->EstablisherFrame = c->Rsp;
        dc->FunctionEntry = NULL;
        dc->ImageBase = 0;
        *c = *(PCONTEXT)(uintptr_t)frame_rsp;
        return NULL;
    }

    PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(c->Rip, &base, NULL);
    dc->ImageBase = base;
    dc->FunctionEntry = f;
    if (!f) {                                    /* leaf function: return address on top */
        dc->EstablisherFrame = c->Rsp;
        c->Rip = *(uint64_t *)(uintptr_t)c->Rsp;
        c->Rsp += 8;
        return NULL;
    }
    PEXCEPTION_ROUTINE h = (PEXCEPTION_ROUTINE)RtlVirtualUnwind(type, base, c->Rip, f, c, &dc->HandlerData,
                                                                &dc->EstablisherFrame, NULL);
    dc->LanguageHandler = h;
    return h;
}

BOOLEAN RtlDispatchException(PEXCEPTION_RECORD rec, PCONTEXT ctx)
{
    if (call_vectored(rec, ctx) == EXCEPTION_CONTINUE_EXECUTION) return 1;

    uint64_t low, high;
    stack_bounds(&low, &high);
    CONTEXT c = *ctx;

    for (int depth = 0; depth < 4096; depth++) {
        CONTEXT frame_ctx = c;
        DISPATCHER_CONTEXT dc;
        memset(&dc, 0, sizeof dc);
        PEXCEPTION_ROUTINE h = unwind_frame(UNW_FLAG_EHANDLER, &c, &dc);

        if (dc.EstablisherFrame < low || dc.EstablisherFrame > high || (dc.EstablisherFrame & 7)) {
            rec->ExceptionFlags |= EXCEPTION_STACK_INVALID;
            return 0;
        }
        if (h) {
            dc.ContextRecord = &frame_ctx;
            EXCEPTION_DISPOSITION d = h(rec, (PVOID)(uintptr_t)dc.EstablisherFrame, ctx, &dc);
            switch (d) {
            case ExceptionContinueExecution:
                if (rec->ExceptionFlags & EXCEPTION_NONCONTINUABLE) {
                    EXCEPTION_RECORD r = { STATUS_NONCONTINUABLE_EXCEPTION, EXCEPTION_NONCONTINUABLE, rec, NULL, 0, { 0 } };
                    RtlRaiseException(&r);
                }
                return 1;
            case ExceptionContinueSearch:
                break;
            case ExceptionNestedException:
                rec->ExceptionFlags |= EXCEPTION_NESTED_CALL;
                break;
            default: {
                EXCEPTION_RECORD r = { STATUS_INVALID_DISPOSITION, EXCEPTION_NONCONTINUABLE, rec, NULL, 0, { 0 } };
                RtlRaiseException(&r);
            }
            }
        }
        /* end of the chain, a stack that does not move up, or off the stack */
        if (!c.Rip || c.Rsp < frame_ctx.Rsp || c.Rsp >= high) return 0;
    }
    return 0;
}

/* ---------------- unhandled exceptions ---------------- */

typedef LONG (*top_filter_fn)(PEXCEPTION_POINTERS);
static volatile top_filter_fn top_filter;

void RtlSetUnhandledExceptionFilter(PVOID filter) { top_filter = (top_filter_fn)filter; }

/* WB_DEBUG: the stack of an unhandled exception, as module+offset */
void wb_backtrace(PCONTEXT ctx)
{
    static CONTEXT c;                            /* static: keep the frame small */
    c = *ctx;
    for (int i = 0; i < 32 && c.Rip; i++) {
        LDR_DATA_TABLE_ENTRY *e;
        char name[64];
        int n = 0;
        uint64_t base = 0;
        if (NT_SUCCESS(LdrFindEntryForAddress((PVOID)(uintptr_t)c.Rip, &e))) {
            base = (uint64_t)(uintptr_t)e->DllBase;
            for (; n < 63 && n < e->BaseDllName.Length / 2; n++) name[n] = (char)e->BaseDllName.Buffer[n];
        }
        name[n] = 0;
        wb_dbg("  #%d %p %s+%p\n", i, (void *)(uintptr_t)c.Rip, n ? name : "?", (void *)(uintptr_t)(c.Rip - base));
        DISPATCHER_CONTEXT dc;
        uint64_t rsp = c.Rsp;
        unwind_frame(UNW_FLAG_NHANDLER, &c, &dc);
        if (c.Rsp <= rsp) break;
    }
}

/* WB_DEBUG: what an unhandled exception was, where, and in which process.
 * Exported for kernel32's UnhandledExceptionFilter (thread start wrappers). */
void WbReportException(PEXCEPTION_RECORD rec, PCONTEXT ctx)
{
    /* WB_DEBUG: the report comes before the program's filter, which often
     * ends the process itself (crash reporters) */
    wb_dbg("ntdll: unhandled exception 0x%x at %p (thread %u)", rec->ExceptionCode, rec->ExceptionAddress, nt_tid());
    if (rec->ExceptionCode == 0xC0000005u && rec->NumberParameters >= 2)
        wb_dbg(": %s at address %p", rec->ExceptionInformation[0] == 1 ? "write" :
               rec->ExceptionInformation[0] == 8 ? "execute" : "read", (void *)rec->ExceptionInformation[1]);
    wb_dbg("\n");
    if (rec->ExceptionCode == 0xC0000005u && rec->NumberParameters >= 2) {
        MEMORY_BASIC_INFORMATION m;
        if (NT_SUCCESS(NtQueryVirtualMemory(NtCurrentProcess(), (PVOID)rec->ExceptionInformation[1], 0, &m, sizeof m, NULL)))
            wb_dbg("  region %p+%p (allocation %p) state 0x%x protect 0x%x\n", m.BaseAddress,
                   (void *)m.RegionSize, m.AllocationBase, m.State, m.Protect);
        if (NT_SUCCESS(NtQueryVirtualMemory(NtCurrentProcess(), (PVOID)(rec->ExceptionInformation[1] - 1), 0, &m, sizeof m, NULL)))
            wb_dbg("  below %p+%p (allocation %p) state 0x%x protect 0x%x\n", m.BaseAddress,
                   (void *)m.RegionSize, m.AllocationBase, m.State, m.Protect);
    }
    wb_backtrace(ctx);
    {
        uint8_t *peb;
        __asm__ volatile("movq %%gs:0x60, %0" : "=r"(peb));
        uint8_t *params = peb ? *(uint8_t **)(peb + 0x20) : NULL;
        if (params) wb_dbg("  command line: %U\n", (UNICODE_STRING *)(params + 0x70));
    }
}

static __attribute__((noreturn)) void unhandled(PEXCEPTION_RECORD rec, PCONTEXT ctx)
{
    WbReportException(rec, ctx);
    top_filter_fn f = top_filter;
    if (f) {
        EXCEPTION_POINTERS ptrs = { rec, ctx };
        LONG r = f(&ptrs);
        if (r == EXCEPTION_CONTINUE_EXECUTION) RtlRestoreContext(ctx, NULL);
        if (r == EXCEPTION_EXECUTE_HANDLER) NtTerminateProcess(NtCurrentProcess(), (NTSTATUS)rec->ExceptionCode);
    }
    NtTerminateProcess(NtCurrentProcess(), (NTSTATUS)rec->ExceptionCode);
    for (;;) {}
}

/* entered from KiUserExceptionDispatcher (context.S) */
__attribute__((noreturn)) void wb_dispatch_exception(PEXCEPTION_RECORD rec, PCONTEXT ctx)
{
    if (RtlDispatchException(rec, ctx)) RtlRestoreContext(ctx, NULL);
    unhandled(rec, ctx);
}

/* ---------------- raising ---------------- */

void RtlRaiseException(PEXCEPTION_RECORD rec)
{
    CONTEXT ctx;
    RtlCaptureContext(&ctx);
    /* report the exception at our caller, as Windows does */
    DISPATCHER_CONTEXT dc;
    unwind_frame(UNW_FLAG_NHANDLER, &ctx, &dc);
    rec->ExceptionAddress = (PVOID)(uintptr_t)ctx.Rip;

    if (RtlDispatchException(rec, &ctx)) RtlRestoreContext(&ctx, NULL);  /* continue after the call */
    unhandled(rec, &ctx);
}

/* ---------------- unwinding ---------------- */

typedef PVOID (*consolidate_fn)(PEXCEPTION_RECORD);

void RtlUnwindEx(PVOID target_frame, PVOID target_ip, PEXCEPTION_RECORD rec, PVOID retval,
                 PCONTEXT out_ctx, PUNWIND_HISTORY_TABLE history)
{
    (void)history;
    EXCEPTION_RECORD local;
    if (!rec) {
        memset(&local, 0, sizeof local);
        local.ExceptionCode = STATUS_UNWIND;
        rec = &local;
    }
    rec->ExceptionFlags |= EXCEPTION_UNWINDING | (target_frame ? 0 : EXCEPTION_EXIT_UNWIND);

    uint64_t low, high;
    stack_bounds(&low, &high);

    CONTEXT c;
    RtlCaptureContext(&c);
    DISPATCHER_CONTEXT dc;
    memset(&dc, 0, sizeof dc);
    unwind_frame(UNW_FLAG_NHANDLER, &c, &dc);      /* start at our caller */

    CONTEXT frame_ctx;
    for (;;) {
        frame_ctx = c;
        memset(&dc, 0, sizeof dc);
        PEXCEPTION_ROUTINE h = unwind_frame(UNW_FLAG_UHANDLER, &c, &dc);
        uint64_t frame = dc.EstablisherFrame;

        if (frame < low || frame > high || (frame & 7)) {
            EXCEPTION_RECORD r = { STATUS_BAD_STACK, EXCEPTION_NONCONTINUABLE, rec, NULL, 0, { 0 } };
            RtlRaiseException(&r);
        }
        if (target_frame && frame > (uint64_t)(uintptr_t)target_frame) {
            EXCEPTION_RECORD r = { STATUS_INVALID_UNWIND_TARGET, EXCEPTION_NONCONTINUABLE, rec, NULL, 0, { 0 } };
            RtlRaiseException(&r);
        }
        if (h) {
            if (frame == (uint64_t)(uintptr_t)target_frame) rec->ExceptionFlags |= EXCEPTION_TARGET_UNWIND;
            dc.TargetIp = (uint64_t)(uintptr_t)target_ip;
            dc.ContextRecord = &frame_ctx;
            dc.HistoryTable = history;
            EXCEPTION_DISPOSITION d = h(rec, (PVOID)(uintptr_t)frame, &frame_ctx, &dc);
            rec->ExceptionFlags &= ~(EXCEPTION_COLLIDED_UNWIND | EXCEPTION_TARGET_UNWIND);
            if (d != ExceptionContinueSearch && d != ExceptionCollidedUnwind) {
                EXCEPTION_RECORD r = { STATUS_INVALID_DISPOSITION, EXCEPTION_NONCONTINUABLE, rec, NULL, 0, { 0 } };
                RtlRaiseException(&r);
            }
        }
        if (frame == (uint64_t)(uintptr_t)target_frame) break;    /* frame_ctx is the target function */
        if (!c.Rip || c.Rsp >= high) {
            if (!target_frame) break;                               /* exit unwind ran to the end */
            EXCEPTION_RECORD r = { STATUS_INVALID_UNWIND_TARGET, EXCEPTION_NONCONTINUABLE, rec, NULL, 0, { 0 } };
            RtlRaiseException(&r);
        }
    }

    if (rec->ExceptionCode == STATUS_UNWIND_CONSOLIDATE && rec->NumberParameters >= 1) {
        /* MSVC C++: the callback runs the catch block and returns where to continue */
        frame_ctx.Rip = (uint64_t)(uintptr_t)((consolidate_fn)rec->ExceptionInformation[0])(rec);
    } else {
        frame_ctx.Rax = (uint64_t)(uintptr_t)retval;
        frame_ctx.Rip = (uint64_t)(uintptr_t)target_ip;
    }
    if (out_ctx) *out_ctx = frame_ctx;
    RtlRestoreContext(&frame_ctx, rec);
}

void RtlUnwind(PVOID target_frame, PVOID target_ip, PEXCEPTION_RECORD rec, PVOID retval)
{
    CONTEXT ctx;
    RtlUnwindEx(target_frame, target_ip, rec, retval, &ctx, NULL);
}

/* ---------------- __C_specific_handler (MSVC C __try / __except / __finally) ---------------- */

typedef struct {
    uint32_t Count;
    struct { uint32_t BeginAddress, EndAddress, HandlerAddress, JumpTarget; } ScopeRecord[1];
} SCOPE_TABLE;

typedef LONG (*filter_fn)(PEXCEPTION_POINTERS, PVOID);
typedef void (*termination_fn)(BOOLEAN, PVOID);

EXCEPTION_DISPOSITION __C_specific_handler(PEXCEPTION_RECORD rec, PVOID frame, PCONTEXT ctx, PDISPATCHER_CONTEXT dc)
{
    const SCOPE_TABLE *t = dc->HandlerData;
    uint64_t base = dc->ImageBase;
    uint32_t pc = (uint32_t)(dc->ControlPc - base);

    if (!(rec->ExceptionFlags & EXCEPTION_UNWIND)) {
        for (uint32_t i = dc->ScopeIndex; i < t->Count; i++) {
            if (pc < t->ScopeRecord[i].BeginAddress || pc >= t->ScopeRecord[i].EndAddress) continue;
            if (!t->ScopeRecord[i].JumpTarget) continue;             /* __finally: not in this phase */
            LONG r;
            if (t->ScopeRecord[i].HandlerAddress == EXCEPTION_EXECUTE_HANDLER) {
                r = EXCEPTION_EXECUTE_HANDLER;
            } else {
                EXCEPTION_POINTERS ptrs = { rec, ctx };
                r = ((filter_fn)(uintptr_t)(base + t->ScopeRecord[i].HandlerAddress))(&ptrs, frame);
            }
            if (r < 0) return ExceptionContinueExecution;
            if (r > 0)
                RtlUnwindEx(frame, (PVOID)(uintptr_t)(base + t->ScopeRecord[i].JumpTarget), rec,
                            (PVOID)(uintptr_t)rec->ExceptionCode, dc->ContextRecord, dc->HistoryTable);
        }
    } else {
        uint32_t target = (uint32_t)(dc->TargetIp - base);
        for (uint32_t i = dc->ScopeIndex; i < t->Count; i++) {
            if (pc < t->ScopeRecord[i].BeginAddress || pc >= t->ScopeRecord[i].EndAddress) continue;
            if ((rec->ExceptionFlags & EXCEPTION_TARGET_UNWIND) &&
                ((t->ScopeRecord[i].JumpTarget && t->ScopeRecord[i].JumpTarget == target) ||
                 (target >= t->ScopeRecord[i].BeginAddress && target < t->ScopeRecord[i].EndAddress)))
                break;                                               /* reached the __except we jump to */
            if (!t->ScopeRecord[i].JumpTarget) {
                dc->ScopeIndex = i + 1;                              /* don't run it twice on collided unwind */
                ((termination_fn)(uintptr_t)(base + t->ScopeRecord[i].HandlerAddress))(1, frame);
            }
        }
    }
    return ExceptionContinueSearch;
}
