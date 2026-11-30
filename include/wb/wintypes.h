/* wintypes.h - Win32 types used by WinBridge's own DLLs.
 * Deliberately independent of the Windows SDK / mingw headers: the DLLs
 * implement this API, so they define it. Tests use the real mingw
 * <windows.h> on the calling side, which checks compatibility from outside.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef WB_WINTYPES_H
#define WB_WINTYPES_H

#include "wb/nttypes.h"

typedef uint32_t DWORD, *LPDWORD;
typedef int32_t  BOOL, *LPBOOL, *PBOOL;
typedef uint8_t  BYTE;
typedef uint16_t WORD;
typedef uint32_t UINT;
typedef void    *LPVOID;
typedef const void *LPCVOID;
typedef char        *LPSTR;
typedef const char  *LPCSTR;
typedef WCHAR       *LPWSTR;
typedef const WCHAR *LPCWSTR;
typedef HANDLE HMODULE, HINSTANCE;
typedef intptr_t (*FARPROC)(void);
typedef DWORD (*LPTHREAD_START_ROUTINE)(LPVOID);
typedef RTL_CRITICAL_SECTION CRITICAL_SECTION, *LPCRITICAL_SECTION;
typedef uint64_t ULONGLONG;
typedef WORD    *LPWORD;
typedef DWORD    LCID, LCTYPE;
typedef WORD     LANGID;
typedef int64_t  LPARAM;
typedef DWORD   *PDWORD;
typedef uint64_t DWORD_PTR;
typedef HANDLE   HLOCAL, *LPHANDLE;
typedef LONG     HRESULT;

typedef struct {
    DWORD  nLength;
    LPVOID lpSecurityDescriptor;
    BOOL   bInheritHandle;
} SECURITY_ATTRIBUTES, *LPSECURITY_ATTRIBUTES;

#define WINAPI
#define TRUE  1
#define FALSE 0

#define INVALID_HANDLE_VALUE ((HANDLE)(intptr_t)-1)
#define INFINITE             0xFFFFFFFFu
#define WAIT_OBJECT_0        0x00000000u
#define WAIT_ABANDONED       0x00000080u
#define WAIT_TIMEOUT         0x00000102u
#define WAIT_IO_COMPLETION        0x000000C0
#define WAIT_FAILED          0xFFFFFFFFu
#define STILL_ACTIVE         0x00000103u
#define TLS_OUT_OF_INDEXES   0xFFFFFFFFu
#define INVALID_FILE_ATTRIBUTES  0xFFFFFFFFu
#define MAX_PATH             260

#define STD_INPUT_HANDLE  ((DWORD)-10)
#define STD_OUTPUT_HANDLE ((DWORD)-11)
#define STD_ERROR_HANDLE  ((DWORD)-12)

#define CREATE_SUSPENDED  0x00000004
#define CREATE_EVENT_MANUAL_RESET   0x1
#define CREATE_EVENT_INITIAL_SET    0x2

#define LMEM_ZEROINIT 0x0040
#define GMEM_ZEROINIT 0x0040

#define ERROR_SUCCESS             0
#define ERROR_INVALID_FUNCTION    1
#define ERROR_ACCESS_DENIED       5
#define ERROR_INVALID_HANDLE      6
#define ERROR_NOT_ENOUGH_MEMORY   8
#define ERROR_NOT_SUPPORTED       50
#define ERROR_INVALID_PARAMETER   87
#define ERROR_CALL_NOT_IMPLEMENTED 120
#define ERROR_ALREADY_EXISTS      183
#define ERROR_INSUFFICIENT_BUFFER 122
#define ERROR_MOD_NOT_FOUND       126
#define ERROR_PROC_NOT_FOUND      127
#define ERROR_INVALID_FLAGS       1004
#define ERROR_NO_UNICODE_TRANSLATION 1113
#define ERROR_TIMEOUT             1460

#define CP_ACP   0
#define CP_OEMCP 1
#define CP_UTF8  65001

#endif
