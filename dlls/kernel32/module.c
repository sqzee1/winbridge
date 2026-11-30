/* module.c - LoadLibrary, GetProcAddress, GetModuleHandle, module names.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "k32.h"

#define LOAD_LIBRARY_AS_DATAFILE           0x00000002
#define LOAD_LIBRARY_AS_IMAGE_RESOURCE     0x00000020
#define LOAD_LIBRARY_AS_DATAFILE_EXCLUSIVE 0x00000040

#define LOAD_WITH_ALTERED_SEARCH_PATH      0x00000008
#define LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR   0x00000100

/* ---- extra DLL directories: SetDllDirectory (one) and AddDllDirectory (a list).
 * They reach the loader as the DllPath of LdrLoadDll, searched before the
 * exe directory. */
#define MAX_DLL_DIRS 16
static RTL_SRWLOCK dll_dirs_lock;
static WCHAR *dll_directory;                    /* SetDllDirectoryW */
static WCHAR *added_dirs[MAX_DLL_DIRS];         /* AddDllDirectory; the cookie is the slot + 1 */

static WCHAR *wdup(LPCWSTR s)
{
    size_t n = 0;
    while (s[n]) n++;
    WCHAR *d = k32_alloc((n + 1) * sizeof(WCHAR));
    if (d) memcpy(d, s, (n + 1) * sizeof(WCHAR));
    return d;
}

static size_t wlen(const WCHAR *s) { size_t n = 0; while (s[n]) n++; return n; }

static void path_add(WCHAR *buf, size_t cap, size_t *len, const WCHAR *dir, size_t n)
{
    if (!n || *len + n + 2 > cap) return;
    if (*len) buf[(*len)++] = ';';
    memcpy(buf + *len, dir, n * sizeof(WCHAR));
    *len += n;
    buf[*len] = 0;
}

/* the DllPath for one load: the DLL's own directory (when asked), then
 * the SetDllDirectory and AddDllDirectory entries; NULL when empty */
static WCHAR *dll_search_path(LPCWSTR name, DWORD flags)
{
    size_t cap = 1024, len = 0;
    WCHAR *buf = k32_alloc(cap * sizeof(WCHAR));
    if (!buf) return NULL;
    buf[0] = 0;
    if (flags & (LOAD_WITH_ALTERED_SEARCH_PATH | LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR)) {
        size_t cut = 0;
        for (size_t i = 0; name[i]; i++) if (name[i] == '\\' || name[i] == '/') cut = i;
        if (cut) path_add(buf, cap, &len, name, cut);
    }
    RtlAcquireSRWLockShared(&dll_dirs_lock);
    if (dll_directory) path_add(buf, cap, &len, dll_directory, wlen(dll_directory));
    for (int i = 0; i < MAX_DLL_DIRS; i++)
        if (added_dirs[i]) path_add(buf, cap, &len, added_dirs[i], wlen(added_dirs[i]));
    RtlReleaseSRWLockShared(&dll_dirs_lock);
    if (!len) { k32_free(buf); return NULL; }
    return buf;
}

K32 BOOL SetDllDirectoryW(LPCWSTR dir)
{
    WCHAR *d = dir && dir[0] ? wdup(dir) : NULL;
    if (dir && dir[0] && !d) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return FALSE; }
    RtlAcquireSRWLockExclusive(&dll_dirs_lock);
    WCHAR *old = dll_directory;
    dll_directory = d;
    RtlReleaseSRWLockExclusive(&dll_dirs_lock);
    if (old) k32_free(old);
    return TRUE;
}

K32 BOOL SetDllDirectoryA(LPCSTR dir)
{
    if (!dir) return SetDllDirectoryW(NULL);
    WCHAR *w = k32_a_to_w(dir);
    if (!w) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return FALSE; }
    BOOL r = SetDllDirectoryW(w);
    k32_free(w);
    return r;
}

K32 DWORD GetDllDirectoryW(DWORD cap, LPWSTR buf)
{
    RtlAcquireSRWLockShared(&dll_dirs_lock);
    size_t n = dll_directory ? wlen(dll_directory) : 0;
    DWORD r;
    if (buf && cap > n) {
        if (n) memcpy(buf, dll_directory, n * sizeof(WCHAR));
        buf[n] = 0;
        r = (DWORD)n;
    } else {
        r = (DWORD)n + 1;
    }
    RtlReleaseSRWLockShared(&dll_dirs_lock);
    return r;
}

K32 PVOID AddDllDirectory(LPCWSTR dir)
{
    if (!dir || !dir[0] || (dir[1] != ':' && dir[0] != '\\')) { SetLastError(ERROR_INVALID_PARAMETER); return NULL; }
    WCHAR *d = wdup(dir);
    if (!d) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
    RtlAcquireSRWLockExclusive(&dll_dirs_lock);
    for (int i = 0; i < MAX_DLL_DIRS; i++)
        if (!added_dirs[i]) {
            added_dirs[i] = d;
            RtlReleaseSRWLockExclusive(&dll_dirs_lock);
            return (PVOID)(ULONG_PTR)(i + 1);
        }
    RtlReleaseSRWLockExclusive(&dll_dirs_lock);
    k32_free(d);
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return NULL;
}

K32 BOOL RemoveDllDirectory(PVOID cookie)
{
    ULONG_PTR i = (ULONG_PTR)cookie - 1;
    if (i >= MAX_DLL_DIRS) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    RtlAcquireSRWLockExclusive(&dll_dirs_lock);
    WCHAR *d = added_dirs[i];
    added_dirs[i] = NULL;
    RtlReleaseSRWLockExclusive(&dll_dirs_lock);
    if (!d) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    k32_free(d);
    return TRUE;
}

/* the exe directory and system32 are always searched; nothing to change */
K32 BOOL SetDefaultDllDirectories(DWORD flags) { (void)flags; return TRUE; }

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
    WCHAR *search = dll_search_path(name, flags);
    NTSTATUS st = LdrLoadDll(search, NULL, &us, &base);
    if (search) k32_free(search);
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
