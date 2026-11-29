/* seh_asm.S - functions with MSVC-style __try/__except/__finally scope
 * tables, written by hand (mingw gcc has no __try). They exercise
 * ntdll's __C_specific_handler, RtlUnwindEx and the unwinder exactly the
 * way MSVC-compiled code does.
 *
 * Scope table (handler data of __C_specific_handler):
 *   .long Count; then per scope: .rva Begin, End; HandlerAddress; JumpTarget
 *   HandlerAddress = 1          -> filter is the constant EXCEPTION_EXECUTE_HANDLER
 *   JumpTarget     = 0          -> __finally (HandlerAddress = termination handler)
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
    .text

/* int seh_try_av(void)
 *   __try { *(int *)0x20 = 1; return 0; } __except (1) { return 1; } */
    .globl  seh_try_av
    .def    seh_try_av; .scl 2; .type 32; .endef
    .seh_proc seh_try_av
seh_try_av:
    sub     $40, %rsp
    .seh_stackalloc 40
    .seh_endprologue
    .seh_handler __C_specific_handler, @except
.Lav_begin:
    mov     $0x20, %eax
    movl    $1, (%rax)
    nop
.Lav_end:
    xor     %eax, %eax
    add     $40, %rsp
    ret
.Lav_target:
    mov     $1, %eax
    add     $40, %rsp
    ret
    .seh_handlerdata
    .long   1
    .rva    .Lav_begin, .Lav_end
    .long   1
    .rva    .Lav_target
    .text
    .seh_endproc

/* int seh_try_call(void (*fn)(void))
 *   __try { fn(); return 0; } __except (test_filter(GetExceptionInformation())) { return code; }
 * rbx holds 0x1111 across the call: after the unwind it must be restored,
 * otherwise -1 is returned. */
    .globl  seh_try_call
    .def    seh_try_call; .scl 2; .type 32; .endef
    .seh_proc seh_try_call
seh_try_call:
    push    %rbx
    .seh_pushreg %rbx
    sub     $32, %rsp
    .seh_stackalloc 32
    .seh_endprologue
    .seh_handler __C_specific_handler, @except
    mov     $0x1111, %ebx
.Lcall_begin:
    call    *%rcx
    nop
.Lcall_end:
    xor     %eax, %eax
    jmp     1f
.Lcall_target:                      /* eax = exception code (RtlUnwindEx return value) */
    cmp     $0x1111, %ebx
    je      1f
    mov     $-1, %eax
1:  add     $32, %rsp
    pop     %rbx
    ret
    .seh_handlerdata
    .long   1
    .rva    .Lcall_begin, .Lcall_end
    .rva    test_filter
    .rva    .Lcall_target
    .text
    .seh_endproc

/* void seh_finally_call(void (*fn)(void))
 *   __try { fn(); } __finally { term_handler(); } */
    .globl  seh_finally_call
    .def    seh_finally_call; .scl 2; .type 32; .endef
    .seh_proc seh_finally_call
seh_finally_call:
    sub     $40, %rsp
    .seh_stackalloc 40
    .seh_endprologue
    .seh_handler __C_specific_handler, @unwind
.Lfin_begin:
    call    *%rcx
    nop
.Lfin_end:
    add     $40, %rsp
    ret
    .seh_handlerdata
    .long   1
    .rva    .Lfin_begin, .Lfin_end
    .rva    term_handler
    .long   0
    .text
    .seh_endproc
