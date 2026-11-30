/* memory.c - virtual memory and heaps.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "k32.h"

K32 LPVOID VirtualAlloc(LPVOID addr, SIZE_T size, DWORD type, DWORD prot)
{
    PVOID base = addr;
    SIZE_T s = size;
    NTSTATUS st = NtAllocateVirtualMemory(NtCurrentProcess(), &base, 0, &s, type, prot);
    if (!NT_SUCCESS(st)) { k32_fail(st); return NULL; }
    return base;
}

K32 BOOL VirtualFree(LPVOID addr, SIZE_T size, DWORD type)
{
    PVOID base = addr;
    SIZE_T s = size;
    NTSTATUS st = NtFreeVirtualMemory(NtCurrentProcess(), &base, &s, type);
    return NT_SUCCESS(st) ? TRUE : k32_fail(st);
}

K32 BOOL VirtualProtect(LPVOID addr, SIZE_T size, DWORD prot, LPDWORD old)
{
    PVOID base = addr;
    SIZE_T s = size;
    ULONG o = 0;
    NTSTATUS st = NtProtectVirtualMemory(NtCurrentProcess(), &base, &s, prot, &o);
    if (!NT_SUCCESS(st)) return k32_fail(st);
    if (old) *old = o;
    return TRUE;
}

K32 SIZE_T VirtualQuery(LPCVOID addr, PMEMORY_BASIC_INFORMATION info, SIZE_T len)
{
    SIZE_T ret = 0;
    NTSTATUS st = NtQueryVirtualMemory(NtCurrentProcess(), (PVOID)addr, MemoryBasicInformation, info, len, &ret);
    if (!NT_SUCCESS(st)) { k32_fail(st); return 0; }
    return ret;
}

/* ---------------- heaps ---------------- */

K32 HANDLE GetProcessHeap(void) { return k32_heap(); }

K32 HANDLE HeapCreate(DWORD flags, SIZE_T initial, SIZE_T max)
{
    HANDLE h = RtlCreateHeap(flags | HEAP_GROWABLE, NULL, max, initial, NULL, NULL);
    if (!h) SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return h;
}

K32 BOOL HeapDestroy(HANDLE heap)
{
    if (RtlDestroyHeap(heap)) { SetLastError(ERROR_INVALID_HANDLE); return FALSE; }
    return TRUE;
}

K32 BOOL HeapFree(HANDLE heap, DWORD flags, LPVOID p)
{
    return RtlFreeHeap(heap, flags, p) ? TRUE : FALSE;
}

/* Local* / Global*: fixed memory only (no moveable handles) */
K32 HANDLE LocalAlloc(UINT flags, SIZE_T n)
{
    void *p = RtlAllocateHeap(k32_heap(), (flags & LMEM_ZEROINIT) ? HEAP_ZERO_MEMORY : 0, n);
    if (!p) SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return p;
}

K32 HANDLE LocalFree(HANDLE h)
{
    if (!h || RtlFreeHeap(k32_heap(), 0, h)) return NULL;
    SetLastError(ERROR_INVALID_HANDLE);
    return h;
}

K32 HANDLE GlobalAlloc(UINT flags, SIZE_T n) { return LocalAlloc(flags & GMEM_ZEROINIT ? LMEM_ZEROINIT : 0, n); }
K32 HANDLE GlobalFree(HANDLE h)              { return LocalFree(h); }

/* fixed blocks: the handle is the pointer, locks are no-ops */
K32 LPVOID LocalLock(HANDLE h)  { return h; }
K32 BOOL   LocalUnlock(HANDLE h) { (void)h; SetLastError(0); return FALSE; }
K32 SIZE_T LocalSize(HANDLE h)  { return h ? RtlSizeHeap(k32_heap(), 0, h) : 0; }
K32 HANDLE LocalHandle(LPCVOID p) { return (HANDLE)p; }
K32 HANDLE LocalReAlloc(HANDLE h, SIZE_T n, UINT flags)
{
    if (!h) return LocalAlloc(flags, n);
    void *p = RtlReAllocateHeap(k32_heap(), (flags & LMEM_ZEROINIT) ? HEAP_ZERO_MEMORY : 0, h, n ? n : 1);
    if (!p) SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return p;
}
K32 LPVOID GlobalLock(HANDLE h)   { return LocalLock(h); }
K32 BOOL   GlobalUnlock(HANDLE h) { return LocalUnlock(h); }
K32 SIZE_T GlobalSize(HANDLE h)   { return LocalSize(h); }
K32 HANDLE GlobalHandle(LPCVOID p) { return (HANDLE)p; }
K32 UINT   GlobalFlags(HANDLE h)  { (void)h; return 0; }
K32 HANDLE GlobalReAlloc(HANDLE h, SIZE_T n, UINT flags) { return LocalReAlloc(h, n, flags & GMEM_ZEROINIT ? LMEM_ZEROINIT : 0); }

/* internal helpers */
void *k32_alloc(SIZE_T n) { return RtlAllocateHeap(k32_heap(), HEAP_ZERO_MEMORY, n); }
void  k32_free(void *p)   { RtlFreeHeap(k32_heap(), 0, p); }
