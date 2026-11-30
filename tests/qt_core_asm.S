/* qt_core_asm.S - an MSVC-style __try/__except(1) around a call, so the
 * qt_core test can stop a C++ exception thrown through Qt5Core frames
 * (their __CxxFrameHandler4 runs destructors while RtlUnwindEx unwinds).
 *
 *   DWORD guarded_call(void (*fn)(void *), void *arg)
 *     __try { fn(arg); return 0; } __except (1) { return exception code; }
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
    .text
    .globl  guarded_call
    .def    guarded_call; .scl 2; .type 32; .endef
    .seh_proc guarded_call
guarded_call:
    sub     $40, %rsp
    .seh_stackalloc 40
    .seh_endprologue
    .seh_handler __C_specific_handler, @except
    mov     %rcx, %rax
    mov     %rdx, %rcx
.Lg_begin:
    call    *%rax
    nop
.Lg_end:
    xor     %eax, %eax
.Lg_target:                         /* eax = exception code (RtlUnwindEx return value) */
    add     $40, %rsp
    ret
    .seh_handlerdata
    .long   1
    .rva    .Lg_begin, .Lg_end
    .long   1
    .rva    .Lg_target
    .text
    .seh_endproc
