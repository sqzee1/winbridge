/* crt.h - internal header of WinBridge msvcrt.dll.
 * Behaviour follows Windows' msvcrt.dll (not UCRT): 32-bit long, "C"
 * locale, 3-digit printf exponents, 17 significant digits.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef WB_CRT_H
#define WB_CRT_H

#include "wb/ntdllapi.h"
#include "wb/wintypes.h"

/* no system headers: mingw's would declare these very functions as dllimport */
typedef __builtin_va_list va_list;
#define va_start(ap, last) __builtin_va_start(ap, last)
#define va_arg(ap, type)   __builtin_va_arg(ap, type)
#define va_end(ap)         __builtin_va_end(ap)

#define CRT __attribute__((used))   /* exported through msvcrt.def */

/* kernel32 (imported) */
__declspec(dllimport) HANDLE GetStdHandle(DWORD);
__declspec(dllimport) BOOL   WriteFile(HANDLE, LPCVOID, DWORD, LPDWORD, LPVOID);
__declspec(dllimport) BOOL   ReadFile(HANDLE, LPVOID, DWORD, LPDWORD, LPVOID);
__declspec(dllimport) BOOL   CloseHandle(HANDLE);
__declspec(dllimport) DWORD  GetLastError(void);
__declspec(dllimport) LPWSTR GetCommandLineW(void);
__declspec(dllimport) __attribute__((noreturn)) void ExitProcess(UINT);
__declspec(dllimport) HANDLE GetProcessHeap(void);
__declspec(dllimport) DWORD  TlsAlloc(void);
__declspec(dllimport) LPVOID TlsGetValue(DWORD);
__declspec(dllimport) BOOL   TlsSetValue(DWORD, LPVOID);
__declspec(dllimport) int    WideCharToMultiByte(UINT, DWORD, LPCWSTR, int, LPSTR, int, LPCSTR, LPBOOL);
__declspec(dllimport) int    MultiByteToWideChar(UINT, DWORD, LPCSTR, int, LPWSTR, int);
__declspec(dllimport) HANDLE CreateFileA(LPCSTR, DWORD, DWORD, LPVOID, DWORD, DWORD, HANDLE);
__declspec(dllimport) BOOL   SetFilePointerEx(HANDLE, LARGE_INTEGER, LARGE_INTEGER *, DWORD);
__declspec(dllimport) BOOL   GetFileAttributesExA(LPCSTR, int, LPVOID);
__declspec(dllimport) DWORD  GetFileAttributesA(LPCSTR);
__declspec(dllimport) BOOL   DeleteFileA(LPCSTR);
__declspec(dllimport) BOOL   MoveFileExA(LPCSTR, LPCSTR, DWORD);
__declspec(dllimport) BOOL   CreateDirectoryA(LPCSTR, LPVOID);
__declspec(dllimport) BOOL   RemoveDirectoryA(LPCSTR);
__declspec(dllimport) BOOL   SetCurrentDirectoryA(LPCSTR);
__declspec(dllimport) DWORD  GetCurrentDirectoryA(DWORD, LPSTR);
__declspec(dllimport) HANDLE FindFirstFileA(LPCSTR, LPVOID);
__declspec(dllimport) BOOL   FindNextFileA(HANDLE, LPVOID);
__declspec(dllimport) BOOL   FindClose(HANDLE);
__declspec(dllimport) DWORD  GetFileType(HANDLE);
__declspec(dllimport) BOOL   GetFileInformationByHandle(HANDLE, LPVOID);
__declspec(dllimport) LPWSTR GetEnvironmentStringsW(void);
__declspec(dllimport) BOOL   FreeEnvironmentStringsW(LPWSTR);
__declspec(dllimport) BOOL   SetEnvironmentVariableA(LPCSTR, LPCSTR);
__declspec(dllimport) void   GetSystemTimeAsFileTime(LPVOID);
__declspec(dllimport) DWORD  GetTimeZoneInformation(LPVOID);
__declspec(dllimport) uint64_t GetTickCount64(void);
__declspec(dllimport) DWORD  GetCurrentProcessId(void);

/* Win32 error -> errno (msvcrt's _dosmaperr) */
int crt_dosmaperr(DWORD err);

/* ---- per-thread data (errno, strtok, rand) ---- */
typedef struct {
    int      err;
    unsigned long doserr;
    char    *strtok_next;
    WCHAR   *wcstok_next;
    unsigned rand_state;
} crt_thread;
crt_thread *crt_td(void);

/* ---- locks (_lock numbers) ---- */
void crt_lock(int n);
void crt_unlock(int n);
#define LOCK_STREAMS 1
#define LOCK_EXIT    8

/* ---- heap ---- */
void *malloc(size_t n);
void *calloc(size_t n, size_t m);
void *realloc(void *p, size_t n);
void  free(void *p);

/* ---- strings used internally ---- */
void  *memcpy(void *d, const void *s, size_t n);
void  *memmove(void *d, const void *s, size_t n);
void  *memset(void *d, int c, size_t n);
int    memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);
int    strcmp(const char *a, const char *b);
size_t wcslen(const WCHAR *s);
char  *strchr(const char *s, int c);
void  *memchr(const void *s, int c, size_t n);
size_t strnlen(const char *s, size_t max);
char  *strcpy(char *d, const char *s);
char  *strcat(char *d, const char *s);

/* ---- stdio ---- */
typedef struct {
    char *_ptr;
    int   _cnt;
    char *_base;
    int   _flag;
    int   _file;
    int   _charbuf;
    int   _bufsiz;
    char *_tmpfname;
} FILE;
#define _IOREAD   0x0001
#define _IOWRT    0x0002
#define _IOMYBUF  0x0008
#define _IOEOF    0x0010
#define _IOERR    0x0020
#define _IOSTRG   0x0040
#define _IORW     0x0080
#define CRT_NSTREAM 20
#define EOF (-1)
extern FILE _iob[];
int    fflush(FILE *f);
int    fputc(int c, FILE *f);
size_t fwrite(const void *p, size_t sz, size_t n, FILE *f);
void   crt_flush_all(void);

/* fd table */
HANDLE crt_fd_handle(int fd);

/* ---- formatting (printf.c) ---- */
typedef struct {
    void  (*put)(void *ctx, const char *s, size_t n);
    void  *ctx;
    size_t count;
} crt_sink;
int crt_vformat(crt_sink *sink, const char *fmt, va_list ap);

/* ---- errno values (msvcrt) ---- */
#define EPERM 1
#define ENOENT 2
#define EBADF 9
#define ENOMEM 12
#define EACCES 13
#define EINVAL 22
#define EMFILE 24
#define ENOSPC 28
#define ERANGE 34
#define EILSEQ 42

void crt_set_errno(int e);

#endif
