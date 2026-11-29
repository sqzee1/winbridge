/* module.c - LoadLibrary, GetProcAddress, GetModuleHandle, module names.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "k32.h"

#define LOAD_LIBRARY_AS_DATAFILE           0x00000002
#define LOAD_LIBRARY_AS_IMAGE_RESOURCE     0x00000020
#define LOAD_LIBRARY_AS_DATAFILE_EXCLUSIVE 0x00000040

K32 HMODULE LoadLibraryExW(LPCWSTR name, HANDLE file, DWORD flags)
{
    (void)file;
    if (!name) { SetLastError(ERROR_INVALID_PARAMETER); return NULL; }
    if (flags & (LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE | LOAD_LIBRARY_AS_DATAFILE_EXCLUSIVE)) {
        SetLastError(120);              /* resource-only loads: with the resource API */
        return NULL;
    }
    UNICODE_STRING us;
    RtlInitUnicodeString(&us, name);
    PVOID base = NULL;
    NTSTATUS st = LdrLoadDll(NULL, NULL, &us, &base);
    if (!NT_SUCCESS(st)) { k32_fail(st); return NULL; }
    return base;
}

K32 HMODULE LoadLibraryW(LPCWSTR name) { return LoadLibraryExW(name, NULL, 0); }

K32 HMODULE LoadLibraryExA(LPCSTR name, HANDLE file, DWORD flags)
{
    if (!name) { SetLastError(ERROR_INVALID_PARAMETER); return NULL; }
    WCHAR *w = k32_a_to_w(name);
    if (!w) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
    HMODULE m = LoadLibraryExW(w, file, flags);
    k32_free(w);
    return m;
}

K32 HMODULE LoadLibraryA(LPCSTR name) { return LoadLibraryExA(name, NULL, 0); }

K32 BOOL FreeLibrary(HMODULE m)
{
    NTSTATUS st = LdrUnloadDll(m);
    return NT_SUCCESS(st) ? TRUE : k32_fail(st);
}

K32 FARPROC GetProcAddress(HMODULE m, LPCSTR name)
{
    ANSI_STRING as;
    PVOID addr = NULL;
    NTSTATUS st;
    if ((uintptr_t)name >> 16) {                    /* by name */
        RtlInitAnsiString(&as, name);
        st = LdrGetProcedureAddress(m, &as, 0, &addr);
    } else {                                        /* MAKEINTRESOURCE(ordinal) */
        st = LdrGetProcedureAddress(m, NULL, (ULONG)(uintptr_t)name, &addr);
    }
    if (!NT_SUCCESS(st)) { k32_fail(st); return NULL; }
    return (FARPROC)addr;
}

K32 HMODULE GetModuleHandleW(LPCWSTR name)
{
    if (!name) return *(HMODULE *)(k32_peb() + 0x10);   /* the exe */
    UNICODE_STRING us;
    RtlInitUnicodeString(&us, name);
    PVOID base = NULL;
    NTSTATUS st = LdrGetDllHandle(NULL, NULL, &us, &base);
    if (!NT_SUCCESS(st)) { k32_fail(st); return NULL; }
    return base;
}

K32 HMODULE GetModuleHandleA(LPCSTR name)
{
    if (!name) return GetModuleHandleW(NULL);
    WCHAR *w = k32_a_to_w(name);
    if (!w) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
    HMODULE m = GetModuleHandleW(w);
    k32_free(w);
    return m;
}

K32 BOOL DisableThreadLibraryCalls(HMODULE m)
{
    NTSTATUS st = LdrDisableThreadCalloutsForDll(m);
    return NT_SUCCESS(st) ? TRUE : k32_fail(st);
}

/* Windows semantics: truncates, NUL-terminates, returns the size and sets
 * ERROR_INSUFFICIENT_BUFFER when the name does not fit. */
K32 DWORD GetModuleFileNameW(HMODULE m, LPWSTR buf, DWORD size)
{
    LDR_DATA_TABLE_ENTRY *e;
    if (!m) m = GetModuleHandleW(NULL);
    if (!NT_SUCCESS(LdrFindEntryForAddress(m, &e)) || e->DllBase != m) {
        SetLastError(ERROR_MOD_NOT_FOUND);
        return 0;
    }
    if (!size) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; }
    DWORD len = e->FullDllName.Length / 2;
    if (len >= size) {
        memcpy(buf, e->FullDllName.Buffer, (size - 1) * 2);
        buf[size - 1] = 0;
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return size;
    }
    memcpy(buf, e->FullDllName.Buffer, len * 2);
    buf[len] = 0;
    SetLastError(ERROR_SUCCESS);
    return len;
}

K32 DWORD GetModuleFileNameA(HMODULE m, LPSTR buf, DWORD size)
{
    WCHAR w[1024];
    DWORD n = GetModuleFileNameW(m, w, 1024);
    if (!n || !size) return 0;
    ULONG bytes = 0;
    RtlUnicodeToUTF8N(buf, size - 1, &bytes, w, n * 2);
    buf[bytes] = 0;
    if (bytes >= size - 1 && n * 2 > bytes) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return size; }
    return bytes;
}
