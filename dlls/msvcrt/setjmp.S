/* setjmp.S - _setjmp / longjmp with the msvcrt _JUMP_BUFFER layout:
 *   0 Frame, 8 Rbx, 0x10 Rsp, 0x18 Rbp, 0x20 Rsi, 0x28 Rdi, 0x30 R12,
 *   0x38 R13, 0x40 R14, 0x48 R15, 0x50 Rip, 0x58 MxCsr(4) FpCsr(2) Spare(2),
 *   0x60 Xmm6 ... 0xF0 Xmm15
 * longjmp restores directly (no SEH unwind of the frames in between, so
 * __finally blocks between setjmp and longjmp do not run: TODO).
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
    .text

/* int _setjmp(jmp_buf buf, void *frame)   rcx = buf, rdx = frame */
    .globl  _setjmp
    .def    _setjmp; .scl 2; .type 32; .endef
    .seh_proc _setjmp
_setjmp:
    .seh_endprologue
    mov     %rdx, 0x00(%rcx)
    mov     %rbx, 0x08(%rcx)
    lea     8(%rsp), %rax              /* caller's rsp after return */
    mov     %rax, 0x10(%rcx)
    mov     %rbp, 0x18(%rcx)
    mov     %rsi, 0x20(%rcx)
    mov     %rdi, 0x28(%rcx)
    mov     %r12, 0x30(%rcx)
    mov     %r13, 0x38(%rcx)
    mov     %r14, 0x40(%rcx)
    mov     %r15, 0x48(%rcx)
    mov     (%rsp), %rax               /* return address */
    mov     %rax, 0x50(%rcx)
    stmxcsr 0x58(%rcx)
    fnstcw  0x5c(%rcx)
    movdqu  %xmm6,  0x60(%rcx)
    movdqu  %xmm7,  0x70(%rcx)
    movdqu  %xmm8,  0x80(%rcx)
    movdqu  %xmm9,  0x90(%rcx)
    movdqu  %xmm10, 0xa0(%rcx)
    movdqu  %xmm11, 0xb0(%rcx)
    movdqu  %xmm12, 0xc0(%rcx)
    movdqu  %xmm13, 0xd0(%rcx)
    movdqu  %xmm14, 0xe0(%rcx)
    movdqu  %xmm15, 0xf0(%rcx)
    xor     %eax, %eax
    ret
    .seh_endproc

/* void longjmp(jmp_buf buf, int value)   rcx = buf, edx = value */
    .globl  longjmp
    .def    longjmp; .scl 2; .type 32; .endef
    .seh_proc longjmp
longjmp:
    .seh_endprologue
    mov     %edx, %eax
    test    %eax, %eax
    jnz     1f
    inc     %eax                       /* longjmp(buf, 0) returns 1 */
1:  mov     0x08(%rcx), %rbx
    mov     0x18(%rcx), %rbp
    mov     0x20(%rcx), %rsi
    mov     0x28(%rcx), %rdi
    mov     0x30(%rcx), %r12
    mov     0x38(%rcx), %r13
    mov     0x40(%rcx), %r14
    mov     0x48(%rcx), %r15
    ldmxcsr 0x58(%rcx)
    fnclex
    fldcw   0x5c(%rcx)
    movdqu  0x60(%rcx), %xmm6
    movdqu  0x70(%rcx), %xmm7
    movdqu  0x80(%rcx), %xmm8
    movdqu  0x90(%rcx), %xmm9
    movdqu  0xa0(%rcx), %xmm10
    movdqu  0xb0(%rcx), %xmm11
    movdqu  0xc0(%rcx), %xmm12
    movdqu  0xd0(%rcx), %xmm13
    movdqu  0xe0(%rcx), %xmm14
    movdqu  0xf0(%rcx), %xmm15
    mov     0x10(%rcx), %rsp
    jmp     *0x50(%rcx)
    .seh_endproc
