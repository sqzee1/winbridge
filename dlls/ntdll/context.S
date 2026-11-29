/* context.S - CPU context capture/restore and the exception entry point.
 * Microsoft x64 ABI (mingw, COFF). Offsets follow include/wb/context.h.
 * Every routine carries SEH unwind info (.seh_*) so the unwinder can walk
 * through it.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
    .text

/* void RtlCaptureContext(CONTEXT *ctx)  -- rcx = ctx
 * Captures the caller's state: Rip = return address, Rsp = caller's rsp. */
    .globl  RtlCaptureContext
    .def    RtlCaptureContext; .scl 2; .type 32; .endef
    .seh_proc RtlCaptureContext
RtlCaptureContext:
    pushfq
    .seh_stackalloc 8
    .seh_endprologue
    mov     %rax, 0x78(%rcx)
    mov     %rcx, 0x80(%rcx)
    mov     %rdx, 0x88(%rcx)
    mov     %rbx, 0x90(%rcx)
    lea     0x10(%rsp), %rax          /* caller rsp: past pushfq + return address */
    mov     %rax, 0x98(%rcx)
    mov     %rbp, 0xa0(%rcx)
    mov     %rsi, 0xa8(%rcx)
    mov     %rdi, 0xb0(%rcx)
    mov     %r8,  0xb8(%rcx)
    mov     %r9,  0xc0(%rcx)
    mov     %r10, 0xc8(%rcx)
    mov     %r11, 0xd0(%rcx)
    mov     %r12, 0xd8(%rcx)
    mov     %r13, 0xe0(%rcx)
    mov     %r14, 0xe8(%rcx)
    mov     %r15, 0xf0(%rcx)
    mov     8(%rsp), %rax             /* return address */
    mov     %rax, 0xf8(%rcx)
    mov     (%rsp), %rax              /* rflags */
    mov     %eax, 0x44(%rcx)
    movw    $0x33, 0x38(%rcx)         /* SegCs: Windows values */
    movw    $0x2b, 0x3a(%rcx)
    movw    $0x2b, 0x3c(%rcx)
    movw    $0x53, 0x3e(%rcx)
    movw    $0x2b, 0x40(%rcx)
    movw    $0x2b, 0x42(%rcx)
    fxsave  0x100(%rcx)               /* FltSave (needs 16-byte aligned CONTEXT) */
    stmxcsr 0x34(%rcx)
    movl    $0x10000f, 0x30(%rcx)     /* CONTEXT_FULL | CONTEXT_SEGMENTS */
    mov     0x78(%rcx), %rax
    popfq
    ret
    .seh_endproc

/* void RtlRestoreContext(CONTEXT *ctx, EXCEPTION_RECORD *rec) -- never returns
 * Loads every register from ctx, switching stack and rip with iretq. */
    .globl  RtlRestoreContext
    .def    RtlRestoreContext; .scl 2; .type 32; .endef
    .seh_proc RtlRestoreContext
RtlRestoreContext:
    .seh_endprologue
    testl   $0x8, 0x30(%rcx)          /* CONTEXT_FLOATING_POINT */
    jz      1f
    fxrstor 0x100(%rcx)
1:  ldmxcsr 0x34(%rcx)
    /* iretq frame on the current stack: ss, rsp, rflags, cs, rip */
    xor     %eax, %eax
    mov     %ss, %ax
    push    %rax
    pushq   0x98(%rcx)
    movl    0x44(%rcx), %eax
    andl    $0xfffffeff, %eax         /* never resume with TF set by accident */
    push    %rax
    mov     %cs, %ax
    push    %rax
    pushq   0xf8(%rcx)
    mov     0x78(%rcx), %rax
    mov     0x88(%rcx), %rdx
    mov     0x90(%rcx), %rbx
    mov     0xa0(%rcx), %rbp
    mov     0xa8(%rcx), %rsi
    mov     0xb0(%rcx), %rdi
    mov     0xb8(%rcx), %r8
    mov     0xc0(%rcx), %r9
    mov     0xc8(%rcx), %r10
    mov     0xd0(%rcx), %r11
    mov     0xd8(%rcx), %r12
    mov     0xe0(%rcx), %r13
    mov     0xe8(%rcx), %r14
    mov     0xf0(%rcx), %r15
    mov     0x80(%rcx), %rcx
    iretq
    .seh_endproc

/* NTSTATUS NtContinue(CONTEXT *ctx, BOOLEAN alert): user-mode restore */
    .globl  NtContinue
    .def    NtContinue; .scl 2; .type 32; .endef
    .seh_proc NtContinue
NtContinue:
    .seh_endprologue
    xor     %edx, %edx
    jmp     RtlRestoreContext
    .seh_endproc

/* KiUserExceptionDispatcher: the host enters here after a fault with
 *   rsp -> WB_EXCEPTION_FRAME { CONTEXT (0x4d0); EXCEPTION_RECORD }
 * The unwinder recognizes this routine and continues the walk from the
 * saved CONTEXT (see ki_frame in except.c). */
    .globl  KiUserExceptionDispatcher
    .def    KiUserExceptionDispatcher; .scl 2; .type 32; .endef
    .seh_proc KiUserExceptionDispatcher
KiUserExceptionDispatcher:
    .seh_endprologue
    mov     %rsp, %rdx                /* CONTEXT* */
    lea     0x4d0(%rsp), %rcx         /* EXCEPTION_RECORD* */
    sub     $0x20, %rsp               /* shadow space, keeps 16-byte alignment */
    call    wb_dispatch_exception     /* does not return */
    int3
    .globl  wb_ki_user_exception_dispatcher_end
wb_ki_user_exception_dispatcher_end:
    nop
    .seh_endproc
