/* path.c - DOS path handling (Rtl*PathName*), current directory, PEB lock.
 *
 * DOS -> NT rules (as Windows):
 *   \\?\x          -> \??\x                       (no normalization)
 *   \\.\x          -> \??\x                       (devices)
 *   X:\a\..\b      -> \??\X:\b                    (normalized)
 *   X:rel          -> current dir if on drive X, else X:\rel
 *   \rel           -> current drive + \rel
 *   rel            -> current directory + rel
 *   NUL, CON, ...  -> \??\NUL
 * '/' is accepted as '\', repeated separators collapse, trailing dots and
 * spaces of a component are dropped.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "ntdll.h"
#include "wb/fileinfo.h"

#define MAX_PATH_CHARS 32767

static RTL_CRITICAL_SECTION peb_lock;
static volatile LONG peb_lock_ready;

void RtlAcquirePebLock(void)
{
    LONG expected = 0;
    if (__atomic_compare_exchange_n(&peb_lock_ready, &expected, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        RtlInitializeCriticalSection(&peb_lock);
        __atomic_store_n(&peb_lock_ready, 2, __ATOMIC_RELEASE);
    }
    while (__atomic_load_n(&peb_lock_ready, __ATOMIC_ACQUIRE) != 2) NtYieldExecution();
    RtlEnterCriticalSection(&peb_lock);
}

void RtlReleasePebLock(void) { RtlLeaveCriticalSection(&peb_lock); }

static UNICODE_STRING *cur_dir(void) { return (UNICODE_STRING *)(nt_params() + PARAMS_CURRENT_DIRECTORY); }

void RtlFreeUnicodeString(PUNICODE_STRING s)
{
    if (s && s->Buffer) RtlFreeHeap(nt_process_heap(), 0, s->Buffer);
    if (s) { s->Buffer = NULL; s->Length = s->MaximumLength = 0; }
}

/* ---- classification ---- */

enum { PT_UNKNOWN, PT_UNC, PT_ABSOLUTE_DRIVE, PT_DRIVE_RELATIVE, PT_ROOTED, PT_RELATIVE, PT_DEVICE, PT_ROOT_LOCAL };

static int is_sep(WCHAR c) { return c == '\\' || c == '/'; }

ULONG RtlDetermineDosPathNameType_U(const WCHAR *p)
{
    if (is_sep(p[0])) {
        if (!is_sep(p[1])) return PT_ROOTED;
        if ((p[2] == '.' || p[2] == '?') && is_sep(p[3])) return PT_DEVICE;
        if ((p[2] == '.' || p[2] == '?') && !p[3]) return PT_ROOT_LOCAL;
        return PT_UNC;
    }
    if (p[0] && p[1] == ':') return is_sep(p[2]) ? PT_ABSOLUTE_DRIVE : PT_DRIVE_RELATIVE;
    return PT_RELATIVE;
}

static int is_device_name(const WCHAR *p)
{
    static const char *const names[] = { "NUL", "CON", "AUX", "PRN", "CONIN$", "CONOUT$" };
    for (size_t i = 0; i < sizeof names / sizeof *names; i++) {
        const char *n = names[i];
        size_t k = 0;
        while (n[k] && wb_towlower(p[k]) == (WCHAR)(n[k] >= 'A' && n[k] <= 'Z' ? n[k] + 32 : n[k])) k++;
        if (!n[k] && (!p[k] || p[k] == ':')) return 1;
    }
    return 0;
}

/* Append normalized components of src to out (which holds a root like
 * "C:\"). root_len: chars of out that ".." may never remove. */
static size_t append_normalized(WCHAR *out, size_t len, size_t root_len, const WCHAR *src, size_t cap)
{
    const WCHAR *p = src;
    while (*p) {
        while (is_sep(*p)) p++;
        if (!*p) break;
        const WCHAR *e = p;
        while (*e && !is_sep(*e)) e++;
        size_t n = (size_t)(e - p);
        if (n == 1 && p[0] == '.') { p = e; continue; }
        if (n == 2 && p[0] == '.' && p[1] == '.') {
            while (len > root_len && out[len - 1] == '\\') len--;      /* drop the last component */
            while (len > root_len && out[len - 1] != '\\') len--;
            p = e;
            continue;
        }
        size_t keep = n;                              /* "name. " -> "name" */
        while (keep && (p[keep - 1] == '.' || p[keep - 1] == ' ')) keep--;
        if (!keep) { p = e; continue; }
        if (len && out[len - 1] != '\\' && len < cap) out[len++] = '\\';
        for (size_t i = 0; i < keep && len < cap; i++) out[len++] = p[i];
        p = e;
    }
    if (*src && is_sep(src[wcslen(src) - 1]) && len && out[len - 1] != '\\' && len < cap) out[len++] = '\\';
    out[len < cap ? len : cap - 1] = 0;
    return len;
}

/* Full DOS path of `name` into out (chars). Returns length in chars. */
static size_t full_path(const WCHAR *name, WCHAR *out, size_t cap)
{
    UNICODE_STRING *cd = cur_dir();
    WCHAR cdrive = cd->Length >= 4 ? cd->Buffer[0] : 'C';
    size_t len = 0;

    switch (RtlDetermineDosPathNameType_U(name)) {
    case PT_DEVICE:
    case PT_ROOT_LOCAL:                               /* \\.\x or \\?\x: kept verbatim */
        len = wcslen(name) < cap - 1 ? wcslen(name) : cap - 1;
        memcpy(out, name, len * 2);
        out[len] = 0;
        return len;
    case PT_ABSOLUTE_DRIVE:
        out[0] = (WCHAR)(name[0] >= 'a' && name[0] <= 'z' ? name[0] - 32 : name[0]);
        out[1] = ':'; out[2] = '\\';
        return append_normalized(out, 3, 3, name + 3, cap);
    case PT_DRIVE_RELATIVE: {
        WCHAR d = (WCHAR)(name[0] >= 'a' && name[0] <= 'z' ? name[0] - 32 : name[0]);
        if (wb_towlower(d) == wb_towlower(cdrive)) {
            len = cd->Length / 2 < cap - 1 ? cd->Length / 2 : cap - 1;
            memcpy(out, cd->Buffer, len * 2);
        } else {
            out[0] = d; out[1] = ':'; out[2] = '\\';
            len = 3;
        }
        return append_normalized(out, len, 3, name + 2, cap);
    }
    case PT_ROOTED:
        out[0] = cdrive; out[1] = ':'; out[2] = '\\';
        return append_normalized(out, 3, 3, name, cap);
    case PT_UNC:
        out[0] = '\\'; out[1] = '\\';
        return append_normalized(out, 2, 2, name + 2, cap);
    default:                                          /* relative */
        if (is_device_name(name)) {
            out[0] = '\\'; out[1] = '\\'; out[2] = '.'; out[3] = '\\';
            size_t k = 0;
            while (name[k] && name[k] != ':' && 4 + k < cap - 1) { out[4 + k] = name[k]; k++; }
            out[4 + k] = 0;
            return 4 + k;
        }
        len = cd->Length / 2 < cap - 1 ? cd->Length / 2 : cap - 1;
        memcpy(out, cd->Buffer, len * 2);
        return append_normalized(out, len, 3, name, cap);
    }
}

ULONG RtlGetFullPathName_U(const WCHAR *name, ULONG size, WCHAR *buffer, WCHAR **file_part)
{
    if (!name || !*name) return 0;
    WCHAR *tmp = RtlAllocateHeap(nt_process_heap(), 0, MAX_PATH_CHARS * 2);
    if (!tmp) return 0;
    RtlAcquirePebLock();
    size_t n = full_path(name, tmp, MAX_PATH_CHARS);
    RtlReleasePebLock();
    ULONG bytes = (ULONG)n * 2;
    if (bytes + 2 > size) { RtlFreeHeap(nt_process_heap(), 0, tmp); return bytes + 2; }
    memcpy(buffer, tmp, bytes + 2);
    RtlFreeHeap(nt_process_heap(), 0, tmp);
    if (file_part) {
        *file_part = NULL;
        if (n && buffer[n - 1] != '\\') {
            size_t i = n;
            while (i && buffer[i - 1] != '\\') i--;
            *file_part = buffer + i;
        }
    }
    return bytes;
}

BOOLEAN RtlDosPathNameToNtPathName_U(const WCHAR *dos, PUNICODE_STRING nt, WCHAR **file_part, PVOID reserved)
{
    (void)reserved;
    if (!dos || !*dos) return 0;
    WCHAR *full = RtlAllocateHeap(nt_process_heap(), 0, MAX_PATH_CHARS * 2);
    if (!full) return 0;
    size_t n;
    ULONG type = RtlDetermineDosPathNameType_U(dos);
    if (type == PT_DEVICE && dos[2] == '?') {         /* \\?\ : verbatim */
        n = wcslen(dos + 4);
        if (n > MAX_PATH_CHARS - 8) n = MAX_PATH_CHARS - 8;
        memcpy(full, u"\\??\\", 8);
        memcpy(full + 4, dos + 4, n * 2);
        n += 4;
        full[n] = 0;
    } else {
        WCHAR *dp = RtlAllocateHeap(nt_process_heap(), 0, MAX_PATH_CHARS * 2);
        if (!dp) { RtlFreeHeap(nt_process_heap(), 0, full); return 0; }
        RtlAcquirePebLock();
        size_t k = full_path(dos, dp, MAX_PATH_CHARS - 8);
        RtlReleasePebLock();
        if (dp[0] == '\\' && dp[1] == '\\' && (dp[2] == '.' || dp[2] == '?') && dp[3] == '\\') {
            memcpy(full, u"\\??\\", 8);               /* \\.\X -> \??\X */
            memcpy(full + 4, dp + 4, (k - 4) * 2);
            n = k;
        } else if (dp[0] == '\\' && dp[1] == '\\') {  /* UNC */
            memcpy(full, u"\\??\\UNC\\", 16);
            memcpy(full + 8, dp + 2, (k - 2) * 2);
            n = k + 6;
        } else {
            memcpy(full, u"\\??\\", 8);
            memcpy(full + 4, dp, k * 2);
            n = k + 4;
        }
        full[n] = 0;
        RtlFreeHeap(nt_process_heap(), 0, dp);
    }
    nt->Buffer = full;
    nt->Length = (USHORT)(n * 2);
    nt->MaximumLength = (USHORT)(n * 2 + 2);
    if (file_part) {
        *file_part = NULL;
        size_t i = n;
        while (i && full[i - 1] != '\\') i--;
        if (i < n) *file_part = full + i;
    }
    return 1;
}

NTSTATUS RtlDosPathNameToNtPathName_U_WithStatus(const WCHAR *dos, PUNICODE_STRING nt, WCHAR **file_part, PVOID r)
{
    if (!dos || !*dos) return STATUS_OBJECT_NAME_INVALID;
    return RtlDosPathNameToNtPathName_U(dos, nt, file_part, r) ? STATUS_SUCCESS : STATUS_NO_MEMORY;
}

/* ---- current directory ---- */

ULONG RtlGetCurrentDirectory_U(ULONG size, WCHAR *buf)
{
    RtlAcquirePebLock();
    UNICODE_STRING *cd = cur_dir();
    ULONG chars = cd->Length / 2;
    if (chars > 3 && cd->Buffer[chars - 1] == '\\') chars--;   /* "C:\dir\" -> "C:\dir", but keep "C:\" */
    ULONG bytes = chars * 2;
    if (bytes + 2 > size) { RtlReleasePebLock(); return bytes + 2; }
    memcpy(buf, cd->Buffer, bytes);
    buf[chars] = 0;
    RtlReleasePebLock();
    return bytes;
}

NTSTATUS RtlSetCurrentDirectory_U(const UNICODE_STRING *dir)
{
    WCHAR *tmp = RtlAllocateHeap(nt_process_heap(), 0, (dir->Length + 2));
    if (!tmp) return STATUS_NO_MEMORY;
    memcpy(tmp, dir->Buffer, dir->Length);
    tmp[dir->Length / 2] = 0;

    UNICODE_STRING nt;
    if (!RtlDosPathNameToNtPathName_U(tmp, &nt, NULL, NULL)) { RtlFreeHeap(nt_process_heap(), 0, tmp); return STATUS_OBJECT_NAME_INVALID; }
    RtlFreeHeap(nt_process_heap(), 0, tmp);

    OBJECT_ATTRIBUTES oa = { sizeof oa, NULL, &nt, OBJ_CASE_INSENSITIVE, NULL, NULL };
    IO_STATUS_BLOCK iosb;
    HANDLE h;
    NTSTATUS st = NtOpenFile(&h, SYNCHRONIZE | 0x20 /* FILE_TRAVERSE */, &oa, &iosb, FILE_SHARE_READ | 2 | 4,
                             FILE_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT);
    if (!NT_SUCCESS(st)) { RtlFreeUnicodeString(&nt); return st; }

    /* store as DOS path with a trailing backslash */
    size_t n = nt.Length / 2 - 4;
    WCHAR *buf = RtlAllocateHeap(nt_process_heap(), 0, (n + 2) * 2 < 520 ? 520 : (n + 2) * 2);
    if (!buf) { NtClose(h); RtlFreeUnicodeString(&nt); return STATUS_NO_MEMORY; }
    memcpy(buf, nt.Buffer + 4, n * 2);
    if (!n || buf[n - 1] != '\\') buf[n++] = '\\';
    buf[n] = 0;
    RtlFreeUnicodeString(&nt);

    RtlAcquirePebLock();
    UNICODE_STRING *cd = cur_dir();
    HANDLE *ch = (HANDLE *)(nt_params() + PARAMS_CURRENT_DIRECTORY + 16);
    if (*ch) NtClose(*ch);
    *ch = h;
    static WCHAR *owned;                              /* the initial buffer belongs to the host: not freed */
    if (owned) RtlFreeHeap(nt_process_heap(), 0, owned);
    owned = buf;
    cd->Buffer = buf;
    cd->Length = (USHORT)(n * 2);
    cd->MaximumLength = (USHORT)((n + 1) * 2);
    RtlReleasePebLock();
    return STATUS_SUCCESS;
}
