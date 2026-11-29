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

/* internal helpers */
void *k32_alloc(SIZE_T n) { return RtlAllocateHeap(k32_heap(), HEAP_ZERO_MEMORY, n); }
void  k32_free(void *p)   { RtlFreeHeap(k32_heap(), 0, p); }
