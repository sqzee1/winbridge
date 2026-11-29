/* call_entry.S - jump from the Linux (System V) world into a PE entry point.
 *
 *   int wb_call_entry(void *entry, void *peb);
 *        rdi = entry, rsi = peb   (System V)
 *
 * The Windows loader starts an exe with rcx = PEB. The callee follows the
 * Microsoft x64 ABI: 16-byte aligned stack at the call, 32 bytes of shadow
 * space reserved by the caller, and rdi/rsi/rbx/rbp/r12-r15/xmm6-15
 * nonvolatile. We only rely on rbx/rbp here, which both ABIs preserve.
 */
    .text
    .globl  wb_call_entry
    .type   wb_call_entry, @function
wb_call_entry:
    push    %rbp
    mov     %rsp, %rbp
    push    %rbx

    mov     %rdi, %rbx          /* entry */
    mov     %rsi, %rcx          /* arg0 (MS ABI) = PEB */

    and     $-16, %rsp          /* align */
    sub     $32, %rsp           /* shadow space */
    call    *%rbx

    lea     -8(%rbp), %rsp
    pop     %rbx
    pop     %rbp
    ret
    .size   wb_call_entry, .-wb_call_entry

    .section .note.GNU-stack,"",@progbits
