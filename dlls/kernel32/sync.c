/* sync.c - handles, waits, events, mutexes, semaphores, critical sections.
 * Named objects (and file mappings) are kept by the wbserver: see
 * src/wbcore/server.h. Win32 names are case sensitive.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "k32.h"

K32 BOOL CloseHandle(HANDLE h)
{
    NTSTATUS st = NtClose(h);
    return NT_SUCCESS(st) ? TRUE : k32_fail(st);
}

static DWORD wait_result(NTSTATUS st)
{
    if (st == STATUS_TIMEOUT) return WAIT_TIMEOUT;
    if (st == STATUS_USER_APC) { NtTestAlert(); return WAIT_IO_COMPLETION; }
    if (NT_SUCCESS(st)) return (DWORD)st;   /* WAIT_OBJECT_0 + i / WAIT_ABANDONED + i */
    k32_fail(st);
    return WAIT_FAILED;
}

K32 DWORD WaitForSingleObjectEx(HANDLE h, DWORD ms, BOOL alertable)
{
    LARGE_INTEGER t;
    return wait_result(NtWaitForSingleObject(h, (BOOLEAN)!!alertable, k32_timeout(ms, &t)));
}

K32 DWORD WaitForSingleObject(HANDLE h, DWORD ms)
{
    return WaitForSingleObjectEx(h, ms, FALSE);
}

K32 DWORD WaitForMultipleObjectsEx(DWORD n, const HANDLE *hs, BOOL all, DWORD ms, BOOL alertable)
{
    LARGE_INTEGER t;
    return wait_result(NtWaitForMultipleObjects(n, (PHANDLE)hs, all ? WaitAll : WaitAny,
                                                (BOOLEAN)!!alertable, k32_timeout(ms, &t)));
}

K32 DWORD WaitForMultipleObjects(DWORD n, const HANDLE *hs, BOOL all, DWORD ms)
{
    return WaitForMultipleObjectsEx(n, hs, all, ms, FALSE);
}

/* ---------------- names ----------------
 * Named objects live in the wbserver, shared by every process of the
 * prefix. As on Windows, Create* opens an existing object of the same
 * name (OBJ_OPENIF) and reports it with ERROR_ALREADY_EXISTS. */

typedef struct {
    OBJECT_ATTRIBUTES oa;
    UNICODE_STRING    us;
    WCHAR            *wide;     /* converted A name, freed by name_done */
} k32_name;

/* NULL: unnamed object that is not inherited */
static POBJECT_ATTRIBUTES name_init(k32_name *n, LPCWSTR name, BOOL inherit, ULONG attrs)
{
    int unnamed = !name || !*name;
    if (unnamed && !inherit) return NULL;
    memset(&n->oa, 0, sizeof n->oa);
    n->oa.Length = sizeof n->oa;
    if (unnamed) { n->oa.Attributes = OBJ_INHERIT; return &n->oa; }
    RtlInitUnicodeString(&n->us, name);
    n->oa.ObjectName = &n->us;
    n->oa.Attributes = attrs | (inherit ? OBJ_INHERIT : 0);
    return &n->oa;
}

static LPCWSTR name_a(k32_name *n, LPCSTR name)
{
    n->wide = name ? k32_a_to_w(name) : NULL;
    return n->wide;
}

static void name_done(k32_name *n) { if (n->wide) k32_free(n->wide); n->wide = NULL; }

/* result of a Create*: handle + last error (0 or ERROR_ALREADY_EXISTS) */
static HANDLE created(NTSTATUS st, HANDLE h)
{
    if (!NT_SUCCESS(st)) { k32_fail(st); return NULL; }
    SetLastError(st == STATUS_OBJECT_NAME_EXISTS ? ERROR_ALREADY_EXISTS : ERROR_SUCCESS);
    return h;
}

static HANDLE opened(NTSTATUS st, HANDLE h)
{
    if (!NT_SUCCESS(st)) { k32_fail(st); return NULL; }
    return h;
}

static BOOL sa_inherit(LPSECURITY_ATTRIBUTES sa) { return sa && sa->bInheritHandle; }

/* ---------------- events ---------------- */

K32 HANDLE CreateEventExW(LPSECURITY_ATTRIBUTES sa, LPCWSTR name, DWORD flags, DWORD access)
{
    (void)access;
    k32_name n = { 0 };
    HANDLE h = NULL;
    NTSTATUS st = NtCreateEvent(&h, 0x1F0003, name_init(&n, name, sa_inherit(sa), OBJ_OPENIF),
                                (flags & CREATE_EVENT_MANUAL_RESET) ? NotificationEvent : SynchronizationEvent,
                                (BOOLEAN)!!(flags & CREATE_EVENT_INITIAL_SET));
    return created(st, h);
}

K32 HANDLE CreateEventW(LPSECURITY_ATTRIBUTES sa, BOOL manual, BOOL initial, LPCWSTR name)
{
    return CreateEventExW(sa, name, (manual ? CREATE_EVENT_MANUAL_RESET : 0) | (initial ? CREATE_EVENT_INITIAL_SET : 0), 0);
}

K32 HANDLE CreateEventA(LPSECURITY_ATTRIBUTES sa, BOOL manual, BOOL initial, LPCSTR name)
{
    k32_name n = { 0 };
    HANDLE h = CreateEventW(sa, manual, initial, name_a(&n, name));
    DWORD e = GetLastError();
    name_done(&n);
    SetLastError(e);
    return h;
}

K32 HANDLE CreateEventExA(LPSECURITY_ATTRIBUTES sa, LPCSTR name, DWORD flags, DWORD access)
{
    k32_name n = { 0 };
    HANDLE h = CreateEventExW(sa, name_a(&n, name), flags, access);
    DWORD e = GetLastError();
    name_done(&n);
    SetLastError(e);
    return h;
}

K32 HANDLE OpenEventW(DWORD access, BOOL inherit, LPCWSTR name)
{
    k32_name n = { 0 };
    POBJECT_ATTRIBUTES oa = name_init(&n, name, inherit, 0);
    if (!oa || !oa->ObjectName) { SetLastError(ERROR_INVALID_PARAMETER); return NULL; }
    HANDLE h = NULL;
    NTSTATUS st = NtOpenEvent(&h, access, oa);
    return opened(st, h);
}

K32 HANDLE OpenEventA(DWORD access, BOOL inherit, LPCSTR name)
{
    k32_name n = { 0 };
    HANDLE h = OpenEventW(access, inherit, name_a(&n, name));
    DWORD e = GetLastError();
    name_done(&n);
    SetLastError(e);
    return h;
}

K32 BOOL SetEvent(HANDLE h)
{
    NTSTATUS st = NtSetEvent(h, NULL);
    return NT_SUCCESS(st) ? TRUE : k32_fail(st);
}

K32 BOOL ResetEvent(HANDLE h)
{
    NTSTATUS st = NtResetEvent(h, NULL);
    return NT_SUCCESS(st) ? TRUE : k32_fail(st);
}

K32 BOOL PulseEvent(HANDLE h)
{
    NTSTATUS st = NtPulseEvent(h, NULL);
    return NT_SUCCESS(st) ? TRUE : k32_fail(st);
}

/* ---------------- mutexes ---------------- */

#define CREATE_MUTEX_INITIAL_OWNER 0x1

K32 HANDLE CreateMutexExW(LPSECURITY_ATTRIBUTES sa, LPCWSTR name, DWORD flags, DWORD access)
{
    (void)access;
    k32_name n = { 0 };
    HANDLE h = NULL;
    NTSTATUS st = NtCreateMutant(&h, 0x1F0001, name_init(&n, name, sa_inherit(sa), OBJ_OPENIF),
                                 (BOOLEAN)!!(flags & CREATE_MUTEX_INITIAL_OWNER));
    return created(st, h);
}

K32 HANDLE CreateMutexW(LPSECURITY_ATTRIBUTES sa, BOOL owner, LPCWSTR name)
{
    return CreateMutexExW(sa, name, owner ? CREATE_MUTEX_INITIAL_OWNER : 0, 0);
}

K32 HANDLE CreateMutexA(LPSECURITY_ATTRIBUTES sa, BOOL owner, LPCSTR name)
{
    k32_name n = { 0 };
    HANDLE h = CreateMutexW(sa, owner, name_a(&n, name));
    DWORD e = GetLastError();
    name_done(&n);
    SetLastError(e);
    return h;
}

K32 HANDLE OpenMutexW(DWORD access, BOOL inherit, LPCWSTR name)
{
    k32_name n = { 0 };
    POBJECT_ATTRIBUTES oa = name_init(&n, name, inherit, 0);
    if (!oa || !oa->ObjectName) { SetLastError(ERROR_INVALID_PARAMETER); return NULL; }
    HANDLE h = NULL;
    NTSTATUS st = NtOpenMutant(&h, access, oa);
    return opened(st, h);
}

K32 HANDLE OpenMutexA(DWORD access, BOOL inherit, LPCSTR name)
{
    k32_name n = { 0 };
    HANDLE h = OpenMutexW(access, inherit, name_a(&n, name));
    DWORD e = GetLastError();
    name_done(&n);
    SetLastError(e);
    return h;
}

K32 BOOL ReleaseMutex(HANDLE h)
{
    NTSTATUS st = NtReleaseMutant(h, NULL);
    return NT_SUCCESS(st) ? TRUE : k32_fail(st);
}

/* ---------------- semaphores ---------------- */

K32 HANDLE CreateSemaphoreExW(LPSECURITY_ATTRIBUTES sa, LONG initial, LONG max, LPCWSTR name, DWORD flags, DWORD access)
{
    (void)flags; (void)access;
    k32_name n = { 0 };
    HANDLE h = NULL;
    NTSTATUS st = NtCreateSemaphore(&h, 0x1F0003, name_init(&n, name, sa_inherit(sa), OBJ_OPENIF), initial, max);
    return created(st, h);
}

K32 HANDLE CreateSemaphoreW(LPSECURITY_ATTRIBUTES sa, LONG initial, LONG max, LPCWSTR name)
{
    return CreateSemaphoreExW(sa, initial, max, name, 0, 0);
}

K32 HANDLE CreateSemaphoreA(LPSECURITY_ATTRIBUTES sa, LONG initial, LONG max, LPCSTR name)
{
    k32_name n = { 0 };
    HANDLE h = CreateSemaphoreW(sa, initial, max, name_a(&n, name));
    DWORD e = GetLastError();
    name_done(&n);
    SetLastError(e);
    return h;
}

K32 HANDLE OpenSemaphoreW(DWORD access, BOOL inherit, LPCWSTR name)
{
    k32_name n = { 0 };
    POBJECT_ATTRIBUTES oa = name_init(&n, name, inherit, 0);
    if (!oa || !oa->ObjectName) { SetLastError(ERROR_INVALID_PARAMETER); return NULL; }
    HANDLE h = NULL;
    NTSTATUS st = NtOpenSemaphore(&h, access, oa);
    return opened(st, h);
}

K32 HANDLE OpenSemaphoreA(DWORD access, BOOL inherit, LPCSTR name)
{
    k32_name n = { 0 };
    HANDLE h = OpenSemaphoreW(access, inherit, name_a(&n, name));
    DWORD e = GetLastError();
    name_done(&n);
    SetLastError(e);
    return h;
}

K32 BOOL ReleaseSemaphore(HANDLE h, LONG count, PLONG previous)
{
    NTSTATUS st = NtReleaseSemaphore(h, count, previous);
    return NT_SUCCESS(st) ? TRUE : k32_fail(st);
}

/* ---------------- file mappings ---------------- */

#define FILE_MAP_COPY       0x0001
#define FILE_MAP_WRITE      0x0002
#define FILE_MAP_READ       0x0004
#define FILE_MAP_EXECUTE    0x0020

K32 HANDLE CreateFileMappingW(HANDLE file, LPSECURITY_ATTRIBUTES sa, DWORD protect, DWORD max_hi, DWORD max_lo, LPCWSTR name)
{
    k32_name n = { 0 };
    LARGE_INTEGER max;
    max.QuadPart = (int64_t)(((uint64_t)max_hi << 32) | max_lo);
    ULONG attrs = protect & 0xFFF00000u;
    if (!attrs) attrs = SEC_COMMIT;
    HANDLE h = NULL;
    NTSTATUS st = NtCreateSection(&h, SECTION_ALL_ACCESS, name_init(&n, name, sa_inherit(sa), OBJ_OPENIF),
                                  &max, protect & 0xFFF, attrs, file == INVALID_HANDLE_VALUE ? NULL : file);
    return created(st, h);
}

K32 HANDLE CreateFileMappingA(HANDLE file, LPSECURITY_ATTRIBUTES sa, DWORD protect, DWORD max_hi, DWORD max_lo, LPCSTR name)
{
    k32_name n = { 0 };
    HANDLE h = CreateFileMappingW(file, sa, protect, max_hi, max_lo, name_a(&n, name));
    DWORD e = GetLastError();
    name_done(&n);
    SetLastError(e);
    return h;
}

K32 HANDLE OpenFileMappingW(DWORD access, BOOL inherit, LPCWSTR name)
{
    k32_name n = { 0 };
    POBJECT_ATTRIBUTES oa = name_init(&n, name, inherit, 0);
    if (!oa || !oa->ObjectName) { SetLastError(ERROR_INVALID_PARAMETER); return NULL; }
    HANDLE h = NULL;
    NTSTATUS st = NtOpenSection(&h, access, oa);
    return opened(st, h);
}

K32 HANDLE OpenFileMappingA(DWORD access, BOOL inherit, LPCSTR name)
{
    k32_name n = { 0 };
    HANDLE h = OpenFileMappingW(access, inherit, name_a(&n, name));
    DWORD e = GetLastError();
    name_done(&n);
    SetLastError(e);
    return h;
}

K32 LPVOID MapViewOfFileEx(HANDLE mapping, DWORD access, DWORD off_hi, DWORD off_lo, SIZE_T size, LPVOID base)
{
    ULONG prot;
    int exec = (access & FILE_MAP_EXECUTE) != 0;
    /* FILE_MAP_ALL_ACCESS has the FILE_MAP_COPY bit too: WRITE wins */
    if (access & FILE_MAP_WRITE)      prot = exec ? PAGE_EXECUTE_READWRITE : PAGE_READWRITE;
    else if (access & FILE_MAP_COPY)  prot = exec ? PAGE_EXECUTE_WRITECOPY : PAGE_WRITECOPY;
    else if (access & FILE_MAP_READ)  prot = exec ? PAGE_EXECUTE_READ : PAGE_READONLY;
    else { SetLastError(ERROR_INVALID_PARAMETER); return NULL; }

    LARGE_INTEGER off;
    off.QuadPart = (int64_t)(((uint64_t)off_hi << 32) | off_lo);
    PVOID addr = base;
    SIZE_T view = size;
    NTSTATUS st = NtMapViewOfSection(mapping, NtCurrentProcess(), &addr, 0, 0, &off, &view, ViewShare, 0, prot);
    if (!NT_SUCCESS(st)) { k32_fail(st); return NULL; }
    return addr;
}

K32 LPVOID MapViewOfFile(HANDLE mapping, DWORD access, DWORD off_hi, DWORD off_lo, SIZE_T size)
{
    return MapViewOfFileEx(mapping, access, off_hi, off_lo, size, NULL);
}

K32 BOOL UnmapViewOfFile(LPCVOID base)
{
    NTSTATUS st = NtUnmapViewOfSection(NtCurrentProcess(), (PVOID)base);
    return NT_SUCCESS(st) ? TRUE : k32_fail(st);
}

K32 BOOL FlushViewOfFile(LPCVOID base, SIZE_T size)
{
    PVOID addr = (PVOID)base;
    SIZE_T s = size;
    IO_STATUS_BLOCK io;
    NTSTATUS st = NtFlushVirtualMemory(NtCurrentProcess(), &addr, &s, &io);
    return NT_SUCCESS(st) ? TRUE : k32_fail(st);
}

/* ---------------- critical sections ----------------
 * Enter/Leave/Delete/Initialize are forwarded to ntdll in kernel32.def.
 * These two need a BOOL (32-bit) result or extra validation. */

K32 BOOL TryEnterCriticalSection(LPCRITICAL_SECTION cs)
{
    return RtlTryEnterCriticalSection(cs) ? TRUE : FALSE;
}

K32 BOOL InitializeCriticalSectionAndSpinCount(LPCRITICAL_SECTION cs, DWORD spin)
{
    RtlInitializeCriticalSectionAndSpinCount(cs, spin);
    return TRUE;
}

K32 BOOL InitializeCriticalSectionEx(LPCRITICAL_SECTION cs, DWORD spin, DWORD flags)
{
    RtlInitializeCriticalSectionEx(cs, spin, flags);
    return TRUE;
}

K32 DWORD SignalObjectAndWait(HANDLE signal, HANDLE wait, DWORD ms, BOOL alertable)
{
    LARGE_INTEGER t;
    return wait_result(NtSignalAndWaitForSingleObject(signal, wait, (BOOLEAN)!!alertable, k32_timeout(ms, &t)));
}
