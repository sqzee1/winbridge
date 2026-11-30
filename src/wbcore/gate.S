/* gate.S - NT service gate: PE code (Microsoft x64) -> wbcore (System V).
 *
 * Reached by `jmp *__wb_gate` from an ntdll stub, so on entry the state is
 * exactly what the Windows kernel sees after `syscall`:
 *
 *   eax          service number
 *   r10,rdx,r8,r9  arguments 1-4 (stub moved rcx to r10, like real ntdll)
 *   [rsp]        return address into the PE caller
 *   [rsp+0x08..0x27]  caller's shadow space
 *   [rsp+0x28 + 8*k]  argument 5+k
 *
 * Microsoft x64 treats rdi, rsi and xmm6-xmm15 as nonvolatile; System V
 * does not, so they are saved here. rbx, rbp, r12-r15 are callee-saved in
 * both ABIs. Return: NTSTATUS in eax.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
    .text
    .globl  wb_gate_entry
    .type   wb_gate_entry, @function
    .p2align 4
wb_gate_entry:
    push    %rbp                /* rsp: entry-8  -> 16-byte aligned */
    mov     %rsp, %rbp
    push    %rdi
    push    %rsi                /* aligned again */
    sub     $240, %rsp          /* 32 regargs + 160 xmm6-15 + 48 rbx/r12-r15; stays aligned */
    mov     %rbx, 192(%rsp)     /* the caller's nonvolatiles, for NtGetContextThread */
    mov     %r12, 200(%rsp)     /* on a thread suspended inside a service (thread.c) */
    mov     %r13, 208(%rsp)
    mov     %r14, 216(%rsp)
    mov     %r15, 224(%rsp)

    movaps  %xmm6,   32(%rsp)
    movaps  %xmm7,   48(%rsp)
    movaps  %xmm8,   64(%rsp)
    movaps  %xmm9,   80(%rsp)
    movaps  %xmm10,  96(%rsp)
    movaps  %xmm11, 112(%rsp)
    movaps  %xmm12, 128(%rsp)
    movaps  %xmm13, 144(%rsp)
    movaps  %xmm14, 160(%rsp)
    movaps  %xmm15, 176(%rsp)

    mov     %r10,  0(%rsp)      /* regargs[0..3] */
    mov     %rdx,  8(%rsp)
    mov     %r8,  16(%rsp)
    mov     %r9,  24(%rsp)

    mov     %eax, %edi          /* service number */
    mov     %rsp, %rsi          /* const uint64_t *regargs */
    lea     0x30(%rbp), %rdx    /* const uint64_t *stackargs = entry_rsp + 0x28 */
    call    wb_dispatch

    movaps   32(%rsp), %xmm6
    movaps   48(%rsp), %xmm7
    movaps   64(%rsp), %xmm8
    movaps   80(%rsp), %xmm9
    movaps   96(%rsp), %xmm10
    movaps  112(%rsp), %xmm11
    movaps  128(%rsp), %xmm12
    movaps  144(%rsp), %xmm13
    movaps  160(%rsp), %xmm14
    movaps  176(%rsp), %xmm15

    add     $240, %rsp
    pop     %rsi
    pop     %rdi
    pop     %rbp
    ret
    .size   wb_gate_entry, .-wb_gate_entry

    .section .note.GNU-stack,"",@progbits
