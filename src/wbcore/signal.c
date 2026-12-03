/* signal.c - Linux signals -> Windows exceptions.
 *
 * A fault in Windows code (any address inside memory the NT memory
 * manager handed out: images or VirtualAlloc'ed code) becomes an
 * exception, exactly like the Windows kernel does it:
 *   1. the handler runs on a per-thread alternate stack
 *   2. it writes CONTEXT + EXCEPTION_RECORD onto the faulting thread's
 *      Windows stack (no red zone on Windows, so below rsp is free)
 *   3. it rewrites the saved registers so that returning from the signal
 *      resumes in ntdll!KiUserExceptionDispatcher with rsp = &frame
 * No Windows code ever runs on the signal stack.
 *
 * Faults in host code are bugs in WinBridge: reported and fatal.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define _GNU_SOURCE
#include "wbcore.h"
#include "teb.h"
#include "wb/context.h"

#include <dlfcn.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <ucontext.h>
#include <unistd.h>
#include <errno.h>
#include <linux/futex.h>
#include <stdatomic.h>
#include <sys/syscall.h>

void *wb_ki_user_exception_dispatcher;   /* ntdll export, set at boot */

#define ALT_STACK_SIZE (64 * 1024)
#define FRAME_SLACK    0x100

static void write_str(const char *s) { ssize_t r = write(2, s, strlen(s)); (void)r; }

static void write_hex(uint64_t v)
{
    char b[19] = "0x";
    for (int i = 17; i >= 2; i--) { b[i] = "0123456789abcdef"[v & 15]; v >>= 4; }
    b[18] = 0;
    write_str(b);
}

/* which host library holds ip: not async-signal-safe, but the process is ending */
static void describe(uint64_t ip)
{
    Dl_info di;
    if (dladdr((void *)ip, &di) && di.dli_fname) {
        write_str(" in ");
        write_str(di.dli_fname);
        write_str("+");
        write_hex(ip - (uint64_t)(uintptr_t)di.dli_fbase);
        if (di.dli_sname) { write_str(" ("); write_str(di.dli_sname); write_str(")"); }
    }
}

/* Debugging: the Windows code addresses on the stack of the service call
 * this thread is in, each as dll+offset (name from the export directory). */
static void win_stack_at(const char *why, const uint64_t *s)
{
    char buf[4096];
    int len = snprintf(buf, sizeof buf, "winbridge: %s (thread %ld), windows return addresses:\n",
                       why, (long)syscall(SYS_gettid));
    uint8_t *teb = wb_teb();
    uintptr_t top = teb ? *(uintptr_t *)(teb + TEB_STACK_BASE) : 0, low = teb ? *(uintptr_t *)(teb + TEB_STACK_LIMIT) : 0;
    if ((uintptr_t)s < low || (uintptr_t)s >= top) top = (uintptr_t)s;   /* not on this thread's Windows stack */
    for (int i = 0, k = 0; (uintptr_t)&s[i] < top && k < 40 && len < (int)sizeof buf - 160; i++) {
        uint64_t a = s[i];
        if (!wb_vm_is_windows_code((void *)(uintptr_t)a)) continue;
        uintptr_t b = wb_vm_image_base(a);
        if (!b) continue;
        k++;
        const char *name = "?";
        const uint8_t *img = (const uint8_t *)b;
        uint32_t pe = *(const uint32_t *)(img + 0x3c);
        uint32_t exp = *(const uint32_t *)(img + pe + 24 + 112);   /* PE32+ data directory 0 */
        if (exp) name = (const char *)(img + *(const uint32_t *)(img + exp + 12));
        len += snprintf(buf + len, sizeof buf - (size_t)len, "  %.40s+0x%lx\n", name, (unsigned long)(a - b));
    }
    if (write(2, buf, (size_t)len) < 0) {}
}

void wb_dbg_win_stack(const char *why)
{
    if (!wb_gate_regs) return;
    char b[160];
    int n = snprintf(b, sizeof b, "winbridge: %s: in a service, args 0x%lx 0x%lx 0x%lx 0x%lx\n", why,
                     (unsigned long)wb_gate_regs[0], (unsigned long)wb_gate_regs[1],
                     (unsigned long)wb_gate_regs[2], (unsigned long)wb_gate_regs[3]);
    if (write(2, b, (size_t)n) < 0) {}
    win_stack_at(why, (const uint64_t *)((const uint8_t *)wb_gate_regs + 240 + 8));
}

/* WB_DEBUG: SIGPWR sent to a thread (tgkill) prints its Windows stack,
 * from the service frame if it is inside one, else from its own rsp. */
static void stack_handler(int sig, siginfo_t *si, void *ucv)
{
    (void)sig; (void)si;
    int saved = errno;
    if (wb_gate_regs) wb_dbg_win_stack("SIGPWR");
    else if (wb_vm_is_windows_code((void *)(uintptr_t)((ucontext_t *)ucv)->uc_mcontext.gregs[REG_RIP]))
        win_stack_at("SIGPWR in windows code",
                     (const uint64_t *)(uintptr_t)((ucontext_t *)ucv)->uc_mcontext.gregs[REG_RSP]);
    errno = saved;
}

static __attribute__((noreturn)) void fatal(const char *what, int sig, uint64_t ip, uint64_t addr, uint64_t sp)
{
    write_str("winbridge: fatal: ");
    write_str(what);
    write_str(" (signal ");
    char n[4] = { (char)('0' + sig / 10), (char)('0' + sig % 10), ')', 0 };
    write_str(n);
    write_str(" at ip ");
    write_hex(ip);
    write_str(", address ");
    write_hex(addr);
    describe(ip);
    if (sp && ip < 0x10000) {                  /* a call through a null pointer: the caller is at [sp] */
        uint64_t ret = *(const uint64_t *)(uintptr_t)sp;
        write_str(", called from ");
        write_hex(ret);
        describe(ret);
    }
    write_str("\n");
    if (wb_gate_regs) {                        /* inside a service: the Windows code addresses on its stack */
        const uint64_t *s = (const uint64_t *)((const uint8_t *)wb_gate_regs + 240 + 8);
        write_str("winbridge: windows return addresses:");
        for (int i = 0, k = 0; i < 2048 && k < 32; i++)
            if (wb_vm_is_windows_code((void *)(uintptr_t)s[i])) { write_str(" "); write_hex(s[i]); k++; }
        write_str("\n");
    }
    signal(sig, SIG_DFL);
    raise(sig);
    _exit(128 + sig);
}

static uint32_t fpe_code(int si_code)
{
    switch (si_code) {
    case FPE_INTDIV: return STATUS_INTEGER_DIVIDE_BY_ZERO;
    case FPE_INTOVF: return STATUS_INTEGER_OVERFLOW;
    case FPE_FLTDIV: return STATUS_FLOAT_DIVIDE_BY_ZERO;
    case FPE_FLTOVF: return STATUS_FLOAT_OVERFLOW;
    case FPE_FLTUND: return STATUS_FLOAT_UNDERFLOW;
    case FPE_FLTRES: return STATUS_FLOAT_INEXACT_RESULT;
    case FPE_FLTSUB: return STATUS_FLOAT_INVALID_OPERATION;
    default:         return STATUS_FLOAT_INVALID_OPERATION;
    }
}

static void handler(int sig, siginfo_t *si, void *ucv)
{
    ucontext_t *uc = ucv;
    greg_t *g = uc->uc_mcontext.gregs;
    uint64_t ip = (uint64_t)g[REG_RIP], addr = (uint64_t)(uintptr_t)si->si_addr;

    if (!wb_cur_thread || !wb_ki_user_exception_dispatcher || !wb_vm_is_windows_code((void *)ip))
        fatal("fault in WinBridge host code", sig, ip, addr, (uint64_t)g[REG_RSP]);

    EXCEPTION_RECORD rec;
    memset(&rec, 0, sizeof rec);
    rec.ExceptionAddress = (PVOID)ip;

    switch (sig) {
    case SIGSEGV:
    case SIGBUS: {
        uint64_t err = (uint64_t)g[REG_ERR];
        ULONG_PTR rw = (err & 0x10) ? 8 : (err & 0x2) ? 1 : 0;   /* exec / write / read */
        rec.ExceptionCode = wb_vm_take_guard((void *)addr) ? STATUS_GUARD_PAGE_VIOLATION : (uint32_t)STATUS_ACCESS_VIOLATION;
        rec.NumberParameters = 2;
        rec.ExceptionInformation[0] = rw;
        rec.ExceptionInformation[1] = addr;
        break;
    }
    case SIGILL:
        rec.ExceptionCode = si->si_code == ILL_PRVOPC ? STATUS_PRIVILEGED_INSTRUCTION : STATUS_ILLEGAL_INSTRUCTION;
        break;
    case SIGFPE:
        rec.ExceptionCode = fpe_code(si->si_code);
        break;
    case SIGTRAP:
        if (si->si_code == TRAP_TRACE) {
            rec.ExceptionCode = STATUS_SINGLE_STEP;
        } else {                          /* int3: report the int3 itself, like Windows */
            rec.ExceptionCode = STATUS_BREAKPOINT;
            ip -= 1;
            rec.ExceptionAddress = (PVOID)ip;
            rec.NumberParameters = 1;
        }
        break;
    default:
        fatal("unexpected signal", sig, ip, addr, 0);
    }

    /* the frame goes onto the Windows stack, below the faulting rsp */
    uint64_t rsp = (uint64_t)g[REG_RSP];
    uint64_t sp = (rsp - sizeof(WB_EXCEPTION_FRAME) - FRAME_SLACK) & ~(uint64_t)15;
    uint8_t *teb = wb_teb();
    uint64_t stack_limit = teb ? *(uint64_t *)(teb + TEB_STACK_LIMIT) : 0;
    if (sp < stack_limit + 0x1000)
        fatal("stack overflow in Windows code (no room to dispatch)", sig, ip, addr, 0);

    WB_EXCEPTION_FRAME *f = (WB_EXCEPTION_FRAME *)sp;
    CONTEXT *c = &f->context;
    memset(c, 0, sizeof *c);
    c->ContextFlags = CONTEXT_FULL | CONTEXT_SEGMENTS;
    c->Rax = (uint64_t)g[REG_RAX]; c->Rcx = (uint64_t)g[REG_RCX];
    c->Rdx = (uint64_t)g[REG_RDX]; c->Rbx = (uint64_t)g[REG_RBX];
    c->Rsp = rsp;                  c->Rbp = (uint64_t)g[REG_RBP];
    c->Rsi = (uint64_t)g[REG_RSI]; c->Rdi = (uint64_t)g[REG_RDI];
    c->R8  = (uint64_t)g[REG_R8];  c->R9  = (uint64_t)g[REG_R9];
    c->R10 = (uint64_t)g[REG_R10]; c->R11 = (uint64_t)g[REG_R11];
    c->R12 = (uint64_t)g[REG_R12]; c->R13 = (uint64_t)g[REG_R13];
    c->R14 = (uint64_t)g[REG_R14]; c->R15 = (uint64_t)g[REG_R15];
    c->Rip = ip;
    c->EFlags = (uint32_t)g[REG_EFL];
    c->SegCs = 0x33; c->SegSs = c->SegDs = c->SegEs = c->SegGs = 0x2b; c->SegFs = 0x53;  /* Windows values */
    if (uc->uc_mcontext.fpregs) {
        memcpy(&c->FltSave, uc->uc_mcontext.fpregs, sizeof c->FltSave);   /* both are FXSAVE layout */
        c->MxCsr = c->FltSave.MxCsr;
    }
    f->record = rec;

    /* resume in the dispatcher instead of the faulting instruction */
    g[REG_RSP] = (greg_t)sp;
    g[REG_RIP] = (greg_t)(uintptr_t)wb_ki_user_exception_dispatcher;
    g[REG_EFL] &= ~(greg_t)0x400;   /* clear DF, both ABIs expect it */
}

/* ---------------- thread suspension (SuspendThread / GetThreadContext) ----------------
 *
 * NtSuspendThread sends wb_suspend_signal() to the thread. The handler
 * records where it found the thread and the matching CONTEXT:
 *   - in PE code: the interrupted registers; it parks right here, in the
 *     handler, until the suspend count drops to zero (PE code holds no
 *     host locks, so this is safe);
 *   - inside a service: the registers the service was entered with (the
 *     gate frame); it keeps running and parks when the service returns
 *     (dispatch.c), so a thread blocked in a wait stays where it is;
 *   - anywhere else in host code (thread start/exit): nothing usable, the
 *     suspender tries again a little later.
 */

static int susp_sig;

int wb_suspend_signal(void) { return susp_sig; }

static void futex_wait_u32(_Atomic uint32_t *w, uint32_t v)
{
    syscall(SYS_futex, (uint32_t *)w, FUTEX_WAIT_PRIVATE, v, NULL, NULL, 0);
}

static void ctx_common(CONTEXT *c)
{
    c->ContextFlags = CONTEXT_FULL | CONTEXT_SEGMENTS;
    c->SegCs = 0x33; c->SegSs = c->SegDs = c->SegEs = c->SegGs = 0x2b; c->SegFs = 0x53;
}

/* gate.S frame: regs[0..3] = rcx(r10) rdx r8 r9, +32 xmm6-15, +192 rbx r12-r15,
 * +240 rsi, +248 rdi, +256 rbp, +264 return address; the caller's rsp
 * after the return is +272. */
void wb_context_from_gate(void *ctx, const uint64_t *regs)
{
    CONTEXT *c = ctx;
    const uint8_t *b = (const uint8_t *)regs;
    memset(c, 0, sizeof *c);
    ctx_common(c);
    c->Rcx = regs[0]; c->Rdx = regs[1]; c->R8 = regs[2]; c->R9 = regs[3]; c->R10 = regs[0];
    memcpy(&c->Rbx, b + 192, 8);
    memcpy(&c->R12, b + 200, 8); memcpy(&c->R13, b + 208, 8);
    memcpy(&c->R14, b + 216, 8); memcpy(&c->R15, b + 224, 8);
    memcpy(&c->Rsi, b + 240, 8); memcpy(&c->Rdi, b + 248, 8);
    memcpy(&c->Rbp, b + 256, 8); memcpy(&c->Rip, b + 264, 8);
    c->Rsp = (uint64_t)(uintptr_t)(b + 272);
    c->EFlags = 0x202;
    c->MxCsr = c->FltSave.MxCsr = 0x1f80;
    c->FltSave.ControlWord = 0x27f;
    for (int i = 0; i < 10; i++) memcpy(&c->FltSave.XmmRegisters[6 + i], b + 32 + 16 * i, 16);
}

void wb_context_from_ucontext(void *ctx, const void *ucv)
{
    CONTEXT *c = ctx;
    const ucontext_t *uc = ucv;
    const greg_t *g = uc->uc_mcontext.gregs;
    memset(c, 0, sizeof *c);
    ctx_common(c);
    c->Rax = (uint64_t)g[REG_RAX]; c->Rcx = (uint64_t)g[REG_RCX];
    c->Rdx = (uint64_t)g[REG_RDX]; c->Rbx = (uint64_t)g[REG_RBX];
    c->Rsp = (uint64_t)g[REG_RSP]; c->Rbp = (uint64_t)g[REG_RBP];
    c->Rsi = (uint64_t)g[REG_RSI]; c->Rdi = (uint64_t)g[REG_RDI];
    c->R8  = (uint64_t)g[REG_R8];  c->R9  = (uint64_t)g[REG_R9];
    c->R10 = (uint64_t)g[REG_R10]; c->R11 = (uint64_t)g[REG_R11];
    c->R12 = (uint64_t)g[REG_R12]; c->R13 = (uint64_t)g[REG_R13];
    c->R14 = (uint64_t)g[REG_R14]; c->R15 = (uint64_t)g[REG_R15];
    c->Rip = (uint64_t)g[REG_RIP];
    c->EFlags = (uint32_t)g[REG_EFL];
    if (uc->uc_mcontext.fpregs) {
        memcpy(&c->FltSave, uc->uc_mcontext.fpregs, sizeof c->FltSave);
        c->MxCsr = c->FltSave.MxCsr;
    }
}

static void susp_handler(int sig, siginfo_t *si, void *ucv)
{
    (void)sig; (void)si;
    wb_object *t = wb_cur_thread;
    if (!t) return;
    int saved = errno;
    uint32_t req = atomic_load(&t->u.thread.susp_req);
    if (wb_gate_regs) {
        if (t->u.thread.susp_ctx) wb_context_from_gate(t->u.thread.susp_ctx, wb_gate_regs);
        t->u.thread.susp_state = WB_SUSP_SERVICE;
    } else if (t->u.thread.entered) {
        if (t->u.thread.susp_ctx) wb_context_from_ucontext(t->u.thread.susp_ctx, ucv);
        t->u.thread.susp_state = WB_SUSP_PE;
    } else {
        t->u.thread.susp_state = WB_SUSP_HOST;
    }
    int park = t->u.thread.susp_state == WB_SUSP_PE;
    atomic_store(&t->u.thread.susp_ack, req);
    syscall(SYS_futex, (uint32_t *)&t->u.thread.susp_ack, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0);
    if (park) {
        uint32_t n;
        while ((n = __atomic_load_n(&t->u.thread.suspend_count, __ATOMIC_ACQUIRE)) != 0)
            futex_wait_u32((_Atomic uint32_t *)&t->u.thread.suspend_count, n);
    }
    errno = saved;
}

int wb_signal_thread_init(void)
{
    stack_t ss;
    ss.ss_sp = mmap(NULL, ALT_STACK_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (ss.ss_sp == MAP_FAILED) return -1;
    ss.ss_size = ALT_STACK_SIZE;
    ss.ss_flags = 0;
    return sigaltstack(&ss, NULL);
}

int wb_signal_init(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = handler;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    susp_sig = SIGRTMIN + 3;
    sigaddset(&sa.sa_mask, susp_sig);           /* no suspension in the middle of dispatching a fault */
    static const int sigs[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP };
    for (size_t i = 0; i < sizeof sigs / sizeof *sigs; i++)
        if (sigaction(sigs[i], &sa, NULL) != 0) return -1;

    if (getenv("WB_DEBUG")) {
        struct sigaction ds;
        memset(&ds, 0, sizeof ds);
        ds.sa_sigaction = stack_handler;
        ds.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART;
        sigemptyset(&ds.sa_mask);
        sigaction(SIGPWR, &ds, NULL);
    }

    struct sigaction ss;
    memset(&ss, 0, sizeof ss);
    ss.sa_sigaction = susp_handler;
    ss.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART;
    sigemptyset(&ss.sa_mask);
    return sigaction(susp_sig, &ss, NULL);
}
