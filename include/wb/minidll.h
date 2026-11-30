/* minidll.h - shared base of WinBridge's small PE DLLs (imm32, ole32,
 * shell32, winmm...): Win32 types, the COM basics and, in exactly one
 * source file per DLL (#define WB_MINIDLL_MAIN first), the few C runtime
 * functions the compiler may call plus a default DllMainCRTStartup.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef WB_MINIDLL_H
#define WB_MINIDLL_H

#include "wb/ntdllapi.h"
#include "wb/usertypes.h"

#define EXPORT __attribute__((used))    /* exported through <dll>.def */
#define IMPORT __declspec(dllimport)

/* ---- COM ---- */
typedef struct { DWORD Data1; WORD Data2, Data3; BYTE Data4[8]; } GUID, IID, CLSID;
typedef const GUID *REFGUID, *REFIID, *REFCLSID;

#define S_OK            ((HRESULT)0)
#define S_FALSE         ((HRESULT)1)
#define E_NOTIMPL       ((HRESULT)0x80004001)
#define E_NOINTERFACE   ((HRESULT)0x80004002)
#define E_POINTER       ((HRESULT)0x80004003)
#define E_FAIL          ((HRESULT)0x80004005)
#define E_OUTOFMEMORY   ((HRESULT)0x8007000E)
#define E_INVALIDARG    ((HRESULT)0x80070057)
#define HRESULT_FROM_WIN32(e) ((HRESULT)((e) ? (0x80070000u | ((e) & 0xFFFF)) : 0))

typedef struct IUnknown IUnknown;
typedef struct {
    HRESULT (*QueryInterface)(IUnknown *self, REFIID riid, void **out);
    ULONG   (*AddRef)(IUnknown *self);
    ULONG   (*Release)(IUnknown *self);
} IUnknownVtbl;
struct IUnknown { const IUnknownVtbl *lpVtbl; };

static inline int guid_eq(const GUID *a, const GUID *b)
{
    const uint64_t *x = (const uint64_t *)a, *y = (const uint64_t *)b;
    return x[0] == y[0] && x[1] == y[1];
}

/* {xxxxxxxx-0000-0000-C000-000000000046}: the classic OLE interfaces */
#define OLE_IID(d1) { d1, 0, 0, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } }

/* ---- kernel32 imports every small DLL may use ---- */
IMPORT void   SetLastError(DWORD);
IMPORT DWORD  GetLastError(void);
IMPORT HANDLE GetProcessHeap(void);
IMPORT HLOCAL LocalAlloc(UINT, SIZE_T);
IMPORT HLOCAL LocalFree(HLOCAL);
IMPORT DWORD  GetEnvironmentVariableW(LPCWSTR, LPWSTR, DWORD);
IMPORT int    MultiByteToWideChar(UINT, DWORD, LPCSTR, int, LPWSTR, int);
IMPORT int    WideCharToMultiByte(UINT, DWORD, LPCWSTR, int, LPSTR, int, LPCSTR, LPBOOL);

static inline void *heap_alloc(SIZE_T n) { return RtlAllocateHeap(GetProcessHeap(), 0, n); }
static inline void *heap_zalloc(SIZE_T n) { return RtlAllocateHeap(GetProcessHeap(), 8 /* HEAP_ZERO_MEMORY */, n); }
static inline void  heap_free(void *p) { if (p) RtlFreeHeap(GetProcessHeap(), 0, p); }

void  *memcpy(void *d, const void *s, size_t n);
void  *memset(void *d, int c, size_t n);
void  *memmove(void *d, const void *s, size_t n);
int    memcmp(const void *a, const void *b, size_t n);
size_t wcslen(const WCHAR *s);
size_t strlen(const char *s);

#ifdef WB_MINIDLL_MAIN
void *memcpy(void *d, const void *s, size_t n) { uint8_t *p = d; const uint8_t *q = s; while (n--) *p++ = *q++; return d; }
void *memset(void *d, int c, size_t n) { uint8_t *p = d; while (n--) *p++ = (uint8_t)c; return d; }
void *memmove(void *d, const void *s, size_t n)
{
    uint8_t *p = d;
    const uint8_t *q = s;
    if (p < q) while (n--) *p++ = *q++;
    else { p += n; q += n; while (n--) *--p = *--q; }
    return d;
}
int memcmp(const void *a, const void *b, size_t n)
{
    const uint8_t *p = a, *q = b;
    for (; n; n--, p++, q++) if (*p != *q) return *p - *q;
    return 0;
}
size_t wcslen(const WCHAR *s) { size_t n = 0; while (s[n]) n++; return n; }
size_t strlen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
#ifndef WB_MINIDLL_OWN_ENTRY
int __stdcall DllMainCRTStartup(void *module, DWORD reason, void *reserved)
{
    (void)module; (void)reason; (void)reserved;
    return 1;
}
#endif
#endif

#endif
