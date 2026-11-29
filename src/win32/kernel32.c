/* kernel32.c - host-side kernel32 slice (temporary).
 * Phase 3 replaces this with kernel32.dll as a real PE DLL on top of ntdll.
 * Until then it already goes through the same NT services as the PE side.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "exports.h"
#include "wbcore/teb.h"
#include "wbcore/wbcore.h"

typedef uint32_t DWORD;
typedef int      BOOL;

#define STD_INPUT_HANDLE  ((DWORD)-10)
#define STD_OUTPUT_HANDLE ((DWORD)-11)
#define STD_ERROR_HANDLE  ((DWORD)-12)
#define INVALID_HANDLE_VALUE ((HANDLE)(intptr_t)-1)

#define ERROR_INVALID_HANDLE    6
#define ERROR_NOT_ENOUGH_MEMORY 8
#define ERROR_HANDLE_EOF        38
#define ERROR_NOT_SUPPORTED     50
#define ERROR_INVALID_PARAMETER 87
#define ERROR_BROKEN_PIPE       109
#define ERROR_DISK_FULL         112
#define ERROR_NOACCESS          998
#define ERROR_GEN_FAILURE       31

/* minimal RtlNtStatusToDosError */
static DWORD status_to_win32(NTSTATUS st)
{
    switch ((uint32_t)st) {
    case (uint32_t)STATUS_SUCCESS:           return 0;
    case (uint32_t)STATUS_INVALID_HANDLE:    return ERROR_INVALID_HANDLE;
    case (uint32_t)STATUS_NO_MEMORY:         return ERROR_NOT_ENOUGH_MEMORY;
    case (uint32_t)STATUS_END_OF_FILE:       return ERROR_HANDLE_EOF;
    case (uint32_t)STATUS_NOT_IMPLEMENTED:   return ERROR_NOT_SUPPORTED;
    case (uint32_t)STATUS_INVALID_PARAMETER: return ERROR_INVALID_PARAMETER;
    case (uint32_t)STATUS_PIPE_BROKEN:       return ERROR_BROKEN_PIPE;
    case (uint32_t)STATUS_DISK_FULL:         return ERROR_DISK_FULL;
    case (uint32_t)STATUS_ACCESS_VIOLATION:  return ERROR_NOACCESS;
    default:                                 return ERROR_GEN_FAILURE;
    }
}

static WINAPI HANDLE k32_GetStdHandle(DWORD which)
{
    unsigned off;
    switch (which) {
    case STD_INPUT_HANDLE:  off = PARAMS_STANDARD_INPUT;  break;
    case STD_OUTPUT_HANDLE: off = PARAMS_STANDARD_OUTPUT; break;
    case STD_ERROR_HANDLE:  off = PARAMS_STANDARD_ERROR;  break;
    default:
        wb_set_last_error(ERROR_INVALID_HANDLE);
        return INVALID_HANDLE_VALUE;
    }
    uint8_t *params = *(uint8_t **)((uint8_t *)wb_peb() + PEB_PROCESS_PARAMETERS);
    return *(HANDLE *)(params + off);
}

static WINAPI BOOL k32_WriteFile(HANDLE h, const void *buf, DWORD len, DWORD *written, void *overlapped)
{
    if (written) *written = 0;
    if (overlapped) { wb_set_last_error(ERROR_INVALID_PARAMETER); return 0; }

    IO_STATUS_BLOCK iosb = {0};
    NTSTATUS st = wb_NtWriteFile(h, NULL, NULL, NULL, &iosb, (PVOID)buf, len, NULL, NULL);
    if (written) *written = (DWORD)iosb.Information;
    if (!NT_SUCCESS(st)) { wb_set_last_error(status_to_win32(st)); return 0; }
    return 1;
}

static WINAPI __attribute__((noreturn)) void k32_ExitProcess(unsigned code)
{
    wb_process_exit((int)code);
}

static WINAPI DWORD k32_GetLastError(void)       { return wb_get_last_error(); }
static WINAPI void  k32_SetLastError(DWORD code) { wb_set_last_error(code); }

const wb_export wb_kernel32_exports[] = {
    { "ExitProcess",  (void *)k32_ExitProcess  },
    { "GetLastError", (void *)k32_GetLastError },
    { "GetStdHandle", (void *)k32_GetStdHandle },
    { "SetLastError", (void *)k32_SetLastError },
    { "WriteFile",    (void *)k32_WriteFile    },
    { NULL, NULL },
};
