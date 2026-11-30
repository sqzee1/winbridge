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
NTDLL_API ULONG    RtlNtStatusToDosError(NTSTATUS status);
NTDLL_API ULONG    RtlGetLastWin32Error(void);
NTDLL_API void     RtlSetLastWin32Error(ULONG err);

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
NTDLL_API NTSTATUS LdrGetProcedureAddress(PVOID Base, const ANSI_STRING *Name, ULONG Ordinal, PVOID *Address);
NTDLL_API NTSTATUS LdrDisableThreadCalloutsForDll(PVOID Base);
NTDLL_API NTSTATUS LdrFindEntryForAddress(PVOID Address, LDR_DATA_TABLE_ENTRY **Entry);

/* ---- threads / process ---- */
NTDLL_API __attribute__((noreturn)) void RtlExitUserThread(NTSTATUS status);
NTDLL_API __attribute__((noreturn)) void RtlExitUserProcess(NTSTATUS status);

#ifdef __cplusplus
}
#endif
#endif
