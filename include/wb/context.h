/* context.h - x64 CONTEXT, EXCEPTION_RECORD and unwind structures.
 * Real Windows layouts (fixed-width types only), shared by the host
 * signal path and ntdll's exception dispatcher.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef WB_CONTEXT_H
#define WB_CONTEXT_H

#include "wb/nttypes.h"

typedef struct {
    uint64_t Low;
    int64_t  High;
} M128A;

typedef struct {               /* = FXSAVE layout, 512 bytes */
    uint16_t ControlWord;
    uint16_t StatusWord;
    uint8_t  TagWord;
    uint8_t  Reserved1;
    uint16_t ErrorOpcode;
    uint32_t ErrorOffset;
    uint16_t ErrorSelector;
    uint16_t Reserved2;
    uint32_t DataOffset;
    uint16_t DataSelector;
    uint16_t Reserved3;
    uint32_t MxCsr;
    uint32_t MxCsr_Mask;
    M128A    FloatRegisters[8];
    M128A    XmmRegisters[16];
    uint8_t  Reserved4[96];
} XMM_SAVE_AREA32;

typedef struct __attribute__((aligned(16))) {
    uint64_t P1Home, P2Home, P3Home, P4Home, P5Home, P6Home;
    uint32_t ContextFlags;
    uint32_t MxCsr;
    uint16_t SegCs, SegDs, SegEs, SegFs, SegGs, SegSs;
    uint32_t EFlags;
    uint64_t Dr0, Dr1, Dr2, Dr3, Dr6, Dr7;
    uint64_t Rax, Rcx, Rdx, Rbx, Rsp, Rbp, Rsi, Rdi;
    uint64_t R8, R9, R10, R11, R12, R13, R14, R15;
    uint64_t Rip;
    XMM_SAVE_AREA32 FltSave;
    M128A    VectorRegister[26];
    uint64_t VectorControl;
    uint64_t DebugControl;
    uint64_t LastBranchToRip, LastBranchFromRip, LastExceptionToRip, LastExceptionFromRip;
} CONTEXT, *PCONTEXT;

_Static_assert(sizeof(XMM_SAVE_AREA32) == 512, "XMM_SAVE_AREA32");
_Static_assert(__builtin_offsetof(CONTEXT, ContextFlags) == 0x30, "CONTEXT.ContextFlags");
_Static_assert(__builtin_offsetof(CONTEXT, EFlags) == 0x44, "CONTEXT.EFlags");
_Static_assert(__builtin_offsetof(CONTEXT, Rax) == 0x78, "CONTEXT.Rax");
_Static_assert(__builtin_offsetof(CONTEXT, Rsp) == 0x98, "CONTEXT.Rsp");
_Static_assert(__builtin_offsetof(CONTEXT, Rip) == 0xF8, "CONTEXT.Rip");
_Static_assert(__builtin_offsetof(CONTEXT, FltSave) == 0x100, "CONTEXT.FltSave");
_Static_assert(sizeof(CONTEXT) == 0x4D0, "CONTEXT size");

#define CONTEXT_AMD64           0x00100000
#define CONTEXT_CONTROL         (CONTEXT_AMD64 | 0x1)
#define CONTEXT_INTEGER         (CONTEXT_AMD64 | 0x2)
#define CONTEXT_SEGMENTS        (CONTEXT_AMD64 | 0x4)
#define CONTEXT_FLOATING_POINT  (CONTEXT_AMD64 | 0x8)
#define CONTEXT_FULL            (CONTEXT_CONTROL | CONTEXT_INTEGER | CONTEXT_FLOATING_POINT)

#define EXCEPTION_MAXIMUM_PARAMETERS 15

typedef struct EXCEPTION_RECORD {
    uint32_t  ExceptionCode;
    uint32_t  ExceptionFlags;
    struct EXCEPTION_RECORD *ExceptionRecord;
    PVOID     ExceptionAddress;
    uint32_t  NumberParameters;
    ULONG_PTR ExceptionInformation[EXCEPTION_MAXIMUM_PARAMETERS];
} EXCEPTION_RECORD, *PEXCEPTION_RECORD;

_Static_assert(sizeof(EXCEPTION_RECORD) == 0x98, "EXCEPTION_RECORD");

typedef struct {
    PEXCEPTION_RECORD ExceptionRecord;
    PCONTEXT          ContextRecord;
} EXCEPTION_POINTERS, *PEXCEPTION_POINTERS;

/* ExceptionFlags */
#define EXCEPTION_NONCONTINUABLE   0x01
#define EXCEPTION_UNWINDING        0x02
#define EXCEPTION_EXIT_UNWIND      0x04
#define EXCEPTION_STACK_INVALID    0x08
#define EXCEPTION_NESTED_CALL      0x10
#define EXCEPTION_TARGET_UNWIND    0x20
#define EXCEPTION_COLLIDED_UNWIND  0x40
#define EXCEPTION_UNWIND           (EXCEPTION_UNWINDING | EXCEPTION_EXIT_UNWIND | EXCEPTION_TARGET_UNWIND | EXCEPTION_COLLIDED_UNWIND)

/* exception codes */
#define STATUS_GUARD_PAGE_VIOLATION      0x80000001u
#define STATUS_DATATYPE_MISALIGNMENT     0x80000002u
#define STATUS_BREAKPOINT                0x80000003u
#define STATUS_SINGLE_STEP               0x80000004u
#define STATUS_LONGJUMP                  0x80000026u
#define STATUS_UNWIND_CONSOLIDATE        0x80000029u
#define STATUS_ILLEGAL_INSTRUCTION       0xC000001Du
#define STATUS_NONCONTINUABLE_EXCEPTION  0xC0000025u
#define STATUS_INVALID_DISPOSITION       0xC0000026u
#define STATUS_FLOAT_DENORMAL_OPERAND    0xC000008Du
#define STATUS_FLOAT_DIVIDE_BY_ZERO      0xC000008Eu
#define STATUS_FLOAT_INEXACT_RESULT      0xC000008Fu
#define STATUS_FLOAT_INVALID_OPERATION   0xC0000090u
#define STATUS_FLOAT_OVERFLOW            0xC0000091u
#define STATUS_FLOAT_STACK_CHECK         0xC0000092u
#define STATUS_FLOAT_UNDERFLOW           0xC0000093u
#define STATUS_INTEGER_DIVIDE_BY_ZERO    0xC0000094u
#define STATUS_INTEGER_OVERFLOW          0xC0000095u
#define STATUS_PRIVILEGED_INSTRUCTION    0xC0000096u
#define STATUS_STACK_OVERFLOW            0xC00000FDu

/* handler results */
typedef enum {
    ExceptionContinueExecution = 0,
    ExceptionContinueSearch    = 1,
    ExceptionNestedException   = 2,
    ExceptionCollidedUnwind    = 3,
} EXCEPTION_DISPOSITION;

#define EXCEPTION_EXECUTE_HANDLER     1
#define EXCEPTION_CONTINUE_SEARCH     0
#define EXCEPTION_CONTINUE_EXECUTION  (-1)

/* ---- unwind data (.pdata / .xdata) ---- */

typedef struct {
    uint32_t BeginAddress;
    uint32_t EndAddress;
    uint32_t UnwindData;      /* RVA of UNWIND_INFO (or of another RUNTIME_FUNCTION if bit 0 set) */
} RUNTIME_FUNCTION, *PRUNTIME_FUNCTION;

#define UNW_FLAG_NHANDLER  0x0
#define UNW_FLAG_EHANDLER  0x1
#define UNW_FLAG_UHANDLER  0x2
#define UNW_FLAG_CHAININFO 0x4

typedef struct UNWIND_HISTORY_TABLE UNWIND_HISTORY_TABLE, *PUNWIND_HISTORY_TABLE;  /* opaque, unused */

typedef struct KNONVOLATILE_CONTEXT_POINTERS KNONVOLATILE_CONTEXT_POINTERS, *PKNONVOLATILE_CONTEXT_POINTERS;

typedef EXCEPTION_DISPOSITION (*PEXCEPTION_ROUTINE)(PEXCEPTION_RECORD rec, PVOID frame, PCONTEXT ctx, PVOID dispatch);

typedef struct {
    ULONG_PTR          ControlPc;
    ULONG_PTR          ImageBase;
    PRUNTIME_FUNCTION  FunctionEntry;
    ULONG_PTR          EstablisherFrame;
    ULONG_PTR          TargetIp;
    PCONTEXT           ContextRecord;
    PEXCEPTION_ROUTINE LanguageHandler;
    PVOID              HandlerData;
    PUNWIND_HISTORY_TABLE HistoryTable;
    uint32_t           ScopeIndex;
    uint32_t           Fill0;
} DISPATCHER_CONTEXT, *PDISPATCHER_CONTEXT;

/* Exception frame the host pushes on the Windows stack before entering
 * ntdll!KiUserExceptionDispatcher (rsp points at `context`). */
typedef struct __attribute__((aligned(16))) {
    CONTEXT          context;
    EXCEPTION_RECORD record;
    uint64_t         _align;
} WB_EXCEPTION_FRAME;

#endif
