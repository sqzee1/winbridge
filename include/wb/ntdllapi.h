/* ntdllapi.h - user-mode ntdll exports (Rtl*, Ldr*) and loader structures.
 * PE side only (mingw). NT services are declared in the generated wbntapi.h.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef WB_NTDLLAPI_H
#define WB_NTDLLAPI_H

#include "wb/nttypes.h"
#include "wbntapi.h"

#ifndef NTDLL_API
#define NTDLL_API __declspec(dllimport)
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ---- loader data: real Windows x64 layout (apps walk these lists) ---- */

typedef struct {
    ULONG      Length;
    BOOLEAN    Initialized;
    PVOID      SsHandle;
    LIST_ENTRY InLoadOrderModuleList;            /* 0x10 */
    LIST_ENTRY InMemoryOrderModuleList;          /* 0x20 */
    LIST_ENTRY InInitializationOrderModuleList;  /* 0x30 */
    PVOID      EntryInProgress;
    BOOLEAN    ShutdownInProgress;
    HANDLE     ShutdownThreadId;
} PEB_LDR_DATA;

typedef struct {
    LIST_ENTRY     InLoadOrderLinks;             /* 0x00 */
    LIST_ENTRY     InMemoryOrderLinks;           /* 0x10 */
    LIST_ENTRY     InInitializationOrderLinks;   /* 0x20 */
    PVOID          DllBase;                      /* 0x30 */
    PVOID          EntryPoint;                   /* 0x38 */
    ULONG          SizeOfImage;                  /* 0x40 */
    UNICODE_STRING FullDllName;                  /* 0x48 */
    UNICODE_STRING BaseDllName;                  /* 0x58 */
    ULONG          Flags;                        /* 0x68 */
    USHORT         ObsoleteLoadCount;            /* 0x6C */
    USHORT         TlsIndex;                     /* 0x6E */
    LIST_ENTRY     HashLinks;                    /* 0x70 */
    ULONG          TimeDateStamp;                /* 0x80 */
    uint8_t        _windows_reserved[0x120 - 0x84];
    /* ---- WinBridge private (beyond the Windows structure) ---- */
    LONG           wb_load_count;                /* -1 = pinned (static import) */
    ULONG          wb_state;
    PVOID          wb_tls_template;              /* static TLS, if any */
    SIZE_T         wb_tls_raw_size;
    SIZE_T         wb_tls_zero_fill;
    PVOID         *wb_tls_callbacks;
    WCHAR          wb_name_buf[260];
} LDR_DATA_TABLE_ENTRY;

_Static_assert(__builtin_offsetof(LDR_DATA_TABLE_ENTRY, DllBase) == 0x30, "LDR DllBase");
_Static_assert(__builtin_offsetof(LDR_DATA_TABLE_ENTRY, BaseDllName) == 0x58, "LDR BaseDllName");
_Static_assert(__builtin_offsetof(PEB_LDR_DATA, InInitializationOrderModuleList) == 0x30, "PEB_LDR_DATA");

#define LDRP_IMAGE_DLL               0x00000004
#define LDRP_ENTRY_PROCESSED         0x00004000
#define LDRP_DONT_CALL_FOR_THREADS   0x00040000
#define LDRP_PROCESS_ATTACH_CALLED   0x00080000

#define DLL_PROCESS_DETACH 0
#define DLL_PROCESS_ATTACH 1
#define DLL_THREAD_ATTACH  2
#define DLL_THREAD_DETACH  3

/* ---- heap ---- */
#define HEAP_NO_SERIALIZE          0x00000001
#define HEAP_GROWABLE              0x00000002
#define HEAP_GENERATE_EXCEPTIONS   0x00000004
#define HEAP_ZERO_MEMORY           0x00000008
#define HEAP_REALLOC_IN_PLACE_ONLY 0x00000010

NTDLL_API HANDLE  RtlCreateHeap(ULONG Flags, PVOID Base, SIZE_T Reserve, SIZE_T Commit, PVOID Lock, PVOID Params);
NTDLL_API HANDLE  RtlDestroyHeap(HANDLE Heap);
NTDLL_API PVOID   RtlAllocateHeap(HANDLE Heap, ULONG Flags, SIZE_T Size);
NTDLL_API BOOLEAN RtlFreeHeap(HANDLE Heap, ULONG Flags, PVOID Ptr);
NTDLL_API PVOID   RtlReAllocateHeap(HANDLE Heap, ULONG Flags, PVOID Ptr, SIZE_T Size);
NTDLL_API SIZE_T  RtlSizeHeap(HANDLE Heap, ULONG Flags, const void *Ptr);

/* ---- critical sections ---- */
NTDLL_API NTSTATUS RtlInitializeCriticalSection(PRTL_CRITICAL_SECTION cs);
NTDLL_API NTSTATUS RtlInitializeCriticalSectionAndSpinCount(PRTL_CRITICAL_SECTION cs, ULONG spin);
NTDLL_API NTSTATUS RtlInitializeCriticalSectionEx(PRTL_CRITICAL_SECTION cs, ULONG spin, ULONG flags);
NTDLL_API NTSTATUS RtlDeleteCriticalSection(PRTL_CRITICAL_SECTION cs);
NTDLL_API NTSTATUS RtlEnterCriticalSection(PRTL_CRITICAL_SECTION cs);
NTDLL_API NTSTATUS RtlLeaveCriticalSection(PRTL_CRITICAL_SECTION cs);
NTDLL_API BOOLEAN  RtlTryEnterCriticalSection(PRTL_CRITICAL_SECTION cs);

/* ---- strings, errors ---- */
NTDLL_API void     RtlInitUnicodeString(PUNICODE_STRING dst, const WCHAR *src);
NTDLL_API void     RtlInitAnsiString(PANSI_STRING dst, const char *src);
NTDLL_API NTSTATUS RtlUTF8ToUnicodeN(WCHAR *dst, ULONG dst_bytes, PULONG result_bytes, const char *src, ULONG src_bytes);
NTDLL_API NTSTATUS RtlUnicodeToUTF8N(char *dst, ULONG dst_bytes, PULONG result_bytes, const WCHAR *src, ULONG src_bytes);
NTDLL_API WCHAR    RtlUpcaseUnicodeChar(WCHAR c);
NTDLL_API WCHAR    RtlDowncaseUnicodeChar(WCHAR c);
NTDLL_API ULONG    RtlNtStatusToDosError(NTSTATUS status);
NTDLL_API ULONG    RtlGetLastWin32Error(void);
NTDLL_API void     RtlSetLastWin32Error(ULONG err);

/* ---- address waits, SRW locks, condition variables, run once (locks.c) ---- */
typedef struct { PVOID Ptr; } RTL_SRWLOCK, *PRTL_SRWLOCK;
typedef struct { PVOID Ptr; } RTL_CONDITION_VARIABLE, *PRTL_CONDITION_VARIABLE;
typedef union  { PVOID Ptr; } RTL_RUN_ONCE, *PRTL_RUN_ONCE;
typedef ULONG (__stdcall *PRTL_RUN_ONCE_INIT_FN)(PRTL_RUN_ONCE, PVOID, PVOID *);
#define RTL_CONDITION_VARIABLE_LOCKMODE_SHARED 0x1
#define RTL_RUN_ONCE_CHECK_ONLY  0x1
#define RTL_RUN_ONCE_ASYNC       0x2
#define RTL_RUN_ONCE_INIT_FAILED 0x4

typedef struct _SLIST_ENTRY { struct _SLIST_ENTRY *Next; } __attribute__((aligned(16))) SLIST_ENTRY, *PSLIST_ENTRY;
typedef union __attribute__((aligned(16))) {
    struct { uint64_t Alignment, Region; };
} SLIST_HEADER, *PSLIST_HEADER;

NTDLL_API NTSTATUS RtlWaitOnAddress(const volatile void *addr, const void *cmp, SIZE_T size, const LARGE_INTEGER *timeout);
NTDLL_API void     RtlWakeAddressAll(const volatile void *addr);
NTDLL_API void     RtlWakeAddressSingle(const volatile void *addr);
NTDLL_API void     RtlInitializeSRWLock(PRTL_SRWLOCK l);
NTDLL_API void     RtlAcquireSRWLockExclusive(PRTL_SRWLOCK l);
NTDLL_API void     RtlAcquireSRWLockShared(PRTL_SRWLOCK l);
NTDLL_API void     RtlReleaseSRWLockExclusive(PRTL_SRWLOCK l);
NTDLL_API void     RtlReleaseSRWLockShared(PRTL_SRWLOCK l);
NTDLL_API BOOLEAN  RtlTryAcquireSRWLockExclusive(PRTL_SRWLOCK l);
NTDLL_API BOOLEAN  RtlTryAcquireSRWLockShared(PRTL_SRWLOCK l);
NTDLL_API void     RtlInitializeConditionVariable(PRTL_CONDITION_VARIABLE cv);
NTDLL_API void     RtlWakeConditionVariable(PRTL_CONDITION_VARIABLE cv);
NTDLL_API void     RtlWakeAllConditionVariable(PRTL_CONDITION_VARIABLE cv);
NTDLL_API NTSTATUS RtlSleepConditionVariableSRW(PRTL_CONDITION_VARIABLE cv, PRTL_SRWLOCK l, const LARGE_INTEGER *timeout, ULONG flags);
NTDLL_API NTSTATUS RtlSleepConditionVariableCS(PRTL_CONDITION_VARIABLE cv, PRTL_CRITICAL_SECTION cs, const LARGE_INTEGER *timeout);
NTDLL_API void     RtlRunOnceInitialize(PRTL_RUN_ONCE once);
NTDLL_API NTSTATUS RtlRunOnceBeginInitialize(PRTL_RUN_ONCE once, ULONG flags, PVOID *context);
NTDLL_API NTSTATUS RtlRunOnceComplete(PRTL_RUN_ONCE once, ULONG flags, PVOID context);
NTDLL_API NTSTATUS RtlRunOnceExecuteOnce(PRTL_RUN_ONCE once, PRTL_RUN_ONCE_INIT_FN fn, PVOID param, PVOID *context);
NTDLL_API void         RtlInitializeSListHead(PSLIST_HEADER h);
NTDLL_API PSLIST_ENTRY RtlFirstEntrySList(const SLIST_HEADER *h);
NTDLL_API USHORT       RtlQueryDepthSList(PSLIST_HEADER h);
NTDLL_API PSLIST_ENTRY RtlInterlockedPushEntrySList(PSLIST_HEADER h, PSLIST_ENTRY e);
NTDLL_API PSLIST_ENTRY RtlInterlockedPopEntrySList(PSLIST_HEADER h);
NTDLL_API PSLIST_ENTRY RtlInterlockedFlushSList(PSLIST_HEADER h);
NTDLL_API PSLIST_ENTRY RtlInterlockedPushListSListEx(PSLIST_HEADER h, PSLIST_ENTRY first, PSLIST_ENTRY last, ULONG count);

/* ---- paths, current directory, environment ---- */
NTDLL_API void     RtlAcquirePebLock(void);
NTDLL_API void     RtlReleasePebLock(void);
NTDLL_API void     RtlFreeUnicodeString(PUNICODE_STRING s);
NTDLL_API ULONG    RtlDetermineDosPathNameType_U(const WCHAR *path);
NTDLL_API BOOLEAN  RtlDosPathNameToNtPathName_U(const WCHAR *dos, PUNICODE_STRING nt, WCHAR **file_part, PVOID reserved);
NTDLL_API ULONG    RtlGetFullPathName_U(const WCHAR *name, ULONG size_bytes, WCHAR *buffer, WCHAR **file_part);
NTDLL_API ULONG    RtlGetCurrentDirectory_U(ULONG size_bytes, WCHAR *buffer);
NTDLL_API NTSTATUS RtlSetCurrentDirectory_U(const UNICODE_STRING *dir);
NTDLL_API NTSTATUS RtlQueryEnvironmentVariable_U(PVOID env, const UNICODE_STRING *name, PUNICODE_STRING value);
NTDLL_API NTSTATUS RtlSetEnvironmentVariable(PVOID *env, const UNICODE_STRING *name, const UNICODE_STRING *value);
NTDLL_API NTSTATUS RtlExpandEnvironmentStrings_U(PVOID env, const UNICODE_STRING *src, PUNICODE_STRING dst, PULONG len);

/* ---- loader ---- */
NTDLL_API NTSTATUS LdrLoadDll(const WCHAR *SearchPath, PULONG Flags, const UNICODE_STRING *Name, PVOID *Base);
NTDLL_API NTSTATUS LdrUnloadDll(PVOID Base);
NTDLL_API NTSTATUS LdrGetDllHandle(const WCHAR *SearchPath, PULONG Flags, const UNICODE_STRING *Name, PVOID *Base);
NTDLL_API NTSTATUS LdrFindResource_U(PVOID Base, const ULONG_PTR *Path, ULONG Level, PVOID *Entry);
NTDLL_API NTSTATUS LdrAccessResource(PVOID Base, PVOID Entry, PVOID *Ptr, PULONG Size);
NTDLL_API NTSTATUS LdrGetProcedureAddress(PVOID Base, const ANSI_STRING *Name, ULONG Ordinal, PVOID *Address);
NTDLL_API NTSTATUS LdrDisableThreadCalloutsForDll(PVOID Base);
NTDLL_API NTSTATUS LdrFindEntryForAddress(PVOID Address, LDR_DATA_TABLE_ENTRY **Entry);

/* ---- threads / process ---- */
NTDLL_API __attribute__((noreturn)) void RtlExitUserThread(NTSTATUS status);
NTDLL_API __attribute__((noreturn)) void RtlExitUserProcess(NTSTATUS status);
/* runs the APCs queued to this thread (NtQueueApcThread, timer routines) */
NTDLL_API NTSTATUS NtTestAlert(void);

#ifdef __cplusplus
}
#endif
#endif
