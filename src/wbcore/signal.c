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

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <ucontext.h>
#include <unistd.h>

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

static __attribute__((noreturn)) void fatal(const char *what, int sig, uint64_t ip, uint64_t addr)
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
    write_str("\n");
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
        fatal("fault in WinBridge host code", sig, ip, addr);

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
        fatal("unexpected signal", sig, ip, addr);
    }

    /* the frame goes onto the Windows stack, below the faulting rsp */
    uint64_t rsp = (uint64_t)g[REG_RSP];
    uint64_t sp = (rsp - sizeof(WB_EXCEPTION_FRAME) - FRAME_SLACK) & ~(uint64_t)15;
    uint8_t *teb = wb_teb();
    uint64_t stack_limit = teb ? *(uint64_t *)(teb + TEB_STACK_LIMIT) : 0;
    if (sp < stack_limit + 0x1000)
        fatal("stack overflow in Windows code (no room to dispatch)", sig, ip, addr);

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
    static const int sigs[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP };
    for (size_t i = 0; i < sizeof sigs / sizeof *sigs; i++)
        if (sigaction(sigs[i], &sa, NULL) != 0) return -1;
    return 0;
}
