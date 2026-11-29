/* kernel32.c - first slice of kernel32.dll. */
#include "exports.h"
#include "../nt/teb.h"

#include <errno.h>
#include <stdint.h>
#include <unistd.h>

typedef void    *HANDLE;
typedef uint32_t DWORD;
typedef int      BOOL;

#define STD_INPUT_HANDLE  ((DWORD)-10)
#define STD_OUTPUT_HANDLE ((DWORD)-11)
#define STD_ERROR_HANDLE  ((DWORD)-12)
#define INVALID_HANDLE_VALUE ((HANDLE)(intptr_t)-1)

#define ERROR_INVALID_HANDLE    6
#define ERROR_INVALID_PARAMETER 87
#define ERROR_BROKEN_PIPE       109

/* Temporary handle encoding until the NT object manager exists:
 * std handles are fd-backed pseudo handles. */
#define FD_HANDLE(fd)  ((HANDLE)(uintptr_t)(0x10 + (fd) * 4))
static int handle_fd(HANDLE h)
{
    uintptr_t v = (uintptr_t)h;
    if (v < 0x10 || v > 0x10 + 2 * 4 || (v & 3)) return -1;
    return (int)((v - 0x10) / 4);
}

static WINAPI HANDLE k32_GetStdHandle(DWORD which)
{
    switch (which) {
    case STD_INPUT_HANDLE:  return FD_HANDLE(0);
    case STD_OUTPUT_HANDLE: return FD_HANDLE(1);
    case STD_ERROR_HANDLE:  return FD_HANDLE(2);
    }
    wb_set_last_error(ERROR_INVALID_HANDLE);
    return INVALID_HANDLE_VALUE;
}

static WINAPI BOOL k32_WriteFile(HANDLE h, const void *buf, DWORD len, DWORD *written, void *overlapped)
{
    if (written) *written = 0;
    if (overlapped) { wb_set_last_error(ERROR_INVALID_PARAMETER); return 0; }

    int fd = handle_fd(h);
    if (fd < 0) { wb_set_last_error(ERROR_INVALID_HANDLE); return 0; }

    DWORD done = 0;
    while (done < len) {
        ssize_t n = write(fd, (const char *)buf + done, len - done);
        if (n < 0) {
            if (errno == EINTR) continue;
            wb_set_last_error(errno == EPIPE ? ERROR_BROKEN_PIPE : ERROR_INVALID_HANDLE);
            if (written) *written = done;
            return 0;
        }
        done += (DWORD)n;
    }
    if (written) *written = done;
    return 1;
}

static WINAPI __attribute__((noreturn)) void k32_ExitProcess(unsigned code)
{
    _exit((int)code);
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
