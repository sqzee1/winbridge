/* call_entry.S - enter Windows code from the Linux (System V) world.
 *
 *   int wb_call_entry(void *entry, void *arg1, void *arg2);
 *        rdi = entry, rsi = arg1, rdx = arg2   (System V)
 *   calls entry(rcx = arg1, rdx = arg2)        (Microsoft x64)
 *
 * Used for ntdll!LdrInitializeThunk(PEB) on the main thread and
 * ntdll!RtlUserThreadStart(start, arg) on new threads.
 * The callee gets a 16-byte aligned stack at the call and 32 bytes of
 * shadow space. Only rbx/rbp are relied on here, preserved by both ABIs.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
    .text
    .globl  wb_call_entry
    .type   wb_call_entry, @function
wb_call_entry:
    push    %rbp
    mov     %rsp, %rbp
    push    %rbx

    mov     %rdi, %rbx          /* entry */
    mov     %rsi, %rcx          /* arg1 */
                                /* arg2 already in rdx */
    and     $-16, %rsp          /* align */
    sub     $32, %rsp           /* shadow space */
    call    *%rbx

    lea     -8(%rbp), %rsp
    pop     %rbx
    pop     %rbp
    ret
    .size   wb_call_entry, .-wb_call_entry

    .section .note.GNU-stack,"",@progbits
