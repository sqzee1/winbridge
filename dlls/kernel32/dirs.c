/* dirs.c - current directory, full paths, system/temp folders, drives,
 * volumes.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "k32.h"

#define ERROR_FILE_NOT_FOUND 2
#define ERROR_PATH_NOT_FOUND 3

/* Copy a W string into an A buffer with Windows' size convention:
 * fits -> chars written (without NUL); otherwise required size with NUL. */
static DWORD out_a(const WCHAR *w, ULONG wchars, LPSTR buf, DWORD size)
{
    ULONG bytes = 0;
    RtlUnicodeToUTF8N(NULL, 0, &bytes, w, wchars * 2);   /* size first */
    if (bytes + 1 > size) return bytes + 1;
    RtlUnicodeToUTF8N(buf, size - 1, &bytes, w, wchars * 2);
    buf[bytes] = 0;
    return bytes;
}

static DWORD out_w(const WCHAR *w, ULONG wchars, LPWSTR buf, DWORD size)
{
    if (wchars + 1 > size) return wchars + 1;
    memcpy(buf, w, wchars * 2);
    buf[wchars] = 0;
    return wchars;
}

/* ---------------- current directory / full path ---------------- */

K32 DWORD GetCurrentDirectoryW(DWORD size, LPWSTR buf)
{
    return RtlGetCurrentDirectory_U(size * 2, buf) / 2;
}

K32 DWORD GetCurrentDirectoryA(DWORD size, LPSTR buf)
{
    WCHAR w[1024];
    DWORD n = GetCurrentDirectoryW(1024, w);
    return n && n < 1024 ? out_a(w, n, buf, size) : 0;
}

K32 BOOL SetCurrentDirectoryW(LPCWSTR dir)
{
    UNICODE_STRING us;
    RtlInitUnicodeString(&us, dir);
    NTSTATUS st = RtlSetCurrentDirectory_U(&us);
    return NT_SUCCESS(st) ? TRUE : k32_fail(st);
}

K32 BOOL SetCurrentDirectoryA(LPCSTR dir)
{
    WCHAR *w = k32_a_to_w(dir);
    BOOL r = w && SetCurrentDirectoryW(w);
    k32_free(w);
    return r;
}

K32 DWORD GetFullPathNameW(LPCWSTR name, DWORD size, LPWSTR buf, LPWSTR *file_part)
{
    if (!name || !*name) { SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    return RtlGetFullPathName_U(name, size * 2, buf, file_part) / 2;
}

K32 DWORD GetFullPathNameA(LPCSTR name, DWORD size, LPSTR buf, LPSTR *file_part)
{
    WCHAR *w = k32_a_to_w(name);
    WCHAR full[1024];
    DWORD n = w ? GetFullPathNameW(w, 1024, full, NULL) : 0;
    k32_free(w);
    if (!n || n >= 1024) return 0;
    DWORD r = out_a(full, n, buf, size);
    if (file_part && r < size) {
        char *s = buf + r;
        while (s > buf && s[-1] != '\\') s--;
        *file_part = *s ? s : NULL;
    }
    return r;
}

K32 DWORD GetLongPathNameW(LPCWSTR in, LPWSTR out, DWORD size)
{
    if (GetFileAttributesW(in) == 0xFFFFFFFFu) return 0;
    return out_w(in, (ULONG)wcslen(in), out, size);   /* no 8.3 names: long == given */
}

K32 DWORD GetShortPathNameW(LPCWSTR in, LPWSTR out, DWORD size) { return GetLongPathNameW(in, out, size); }

/* ---------------- well-known folders ---------------- */

static const WCHAR WINDIR[] = u"C:\\windows";
static const WCHAR SYSDIR[] = u"C:\\windows\\system32";

K32 UINT GetWindowsDirectoryW(LPWSTR buf, UINT size)       { return out_w(WINDIR, 10, buf, size); }
K32 UINT GetSystemWindowsDirectoryW(LPWSTR buf, UINT size) { return out_w(WINDIR, 10, buf, size); }
K32 UINT GetSystemDirectoryW(LPWSTR buf, UINT size)        { return out_w(SYSDIR, 19, buf, size); }
K32 UINT GetWindowsDirectoryA(LPSTR buf, UINT size)        { return out_a(WINDIR, 10, buf, size); }
K32 UINT GetSystemDirectoryA(LPSTR buf, UINT size)         { return out_a(SYSDIR, 19, buf, size); }

K32 DWORD GetTempPathW(DWORD size, LPWSTR buf)
{
    WCHAR tmp[600];
    DWORD n = GetEnvironmentVariableW(u"TMP", tmp, 599);
    if (!n || n >= 599) n = GetEnvironmentVariableW(u"TEMP", tmp, 599);
    if (!n || n >= 599) n = GetEnvironmentVariableW(u"USERPROFILE", tmp, 599);
    if (!n || n >= 599) { memcpy(tmp, WINDIR, sizeof WINDIR); n = 10; }
    if (tmp[n - 1] != '\\') { tmp[n++] = '\\'; tmp[n] = 0; }
    WCHAR full[600];
    DWORD f = GetFullPathNameW(tmp, 600, full, NULL);
    if (!f || f >= 599) return 0;
    if (full[f - 1] != '\\') { full[f++] = '\\'; full[f] = 0; }
    return out_w(full, f, buf, size);
}

K32 DWORD GetTempPathA(DWORD size, LPSTR buf)
{
    WCHAR w[1024];
    DWORD n = GetTempPathW(1024, w);
    return n && n < 1024 ? out_a(w, n, buf, size) : 0;
}

HANDLE CreateFileW(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
ULONGLONG GetTickCount64(void);

K32 UINT GetTempFileNameW(LPCWSTR path, LPCWSTR prefix, UINT unique, LPWSTR out)
{
    size_t pl = wcslen(path);
    if (pl > 240) { SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    UINT n = unique ? unique : (UINT)(GetTickCount64() & 0xFFFF);
    for (int tries = 0; tries < 0x10000; tries++, n = (n + 1) & 0xFFFF) {
        if (!n) n = 1;
        size_t o = 0;
        memcpy(out, path, pl * 2);
        o = pl;
        if (o && out[o - 1] != '\\') out[o++] = '\\';
        for (int i = 0; prefix && prefix[i] && i < 3; i++) out[o++] = prefix[i];
        for (int s = 12; s >= 0; s -= 4) out[o++] = (WCHAR)"0123456789ABCDEF"[(n >> s) & 15];
        memcpy(out + o, u".tmp", 10);
        if (unique) return unique;                    /* caller-chosen number: name only */
        HANDLE h = CreateFileW(out, 0x40000000, 0, NULL, 1 /* CREATE_NEW */, 0x80, NULL);
        if (h != INVALID_HANDLE_VALUE) { NtClose(h); return n; }
        if (GetLastError() != 80 /* ERROR_FILE_EXISTS */) return 0;
    }
    return 0;
}

K32 UINT GetTempFileNameA(LPCSTR path, LPCSTR prefix, UINT unique, LPSTR out)
{
    WCHAR *wp = k32_a_to_w(path), *wx = k32_a_to_w(prefix ? prefix : ""), wo[300];
    UINT r = (wp && wx) ? GetTempFileNameW(wp, wx, unique, wo) : 0;
    if (r) out_a(wo, (ULONG)wcslen(wo), out, 260);
    k32_free(wp);
    k32_free(wx);
    return r;
}

/* ---------------- drives / volumes ---------------- */

static int drive_exists(WCHAR letter)
{
    WCHAR root[] = { '\\', '?', '?', '\\', letter, ':', '\\', 0 };
    UNICODE_STRING us;
    RtlInitUnicodeString(&us, root);
    OBJECT_ATTRIBUTES oa = { sizeof oa, NULL, &us, OBJ_CASE_INSENSITIVE, NULL, NULL };
    FILE_BASIC_INFORMATION bi;
    return NT_SUCCESS(NtQueryAttributesFile(&oa, &bi));
}

K32 DWORD GetLogicalDrives(void)
{
    DWORD mask = 0;
    for (int i = 0; i < 26; i++) if (drive_exists((WCHAR)('A' + i))) mask |= 1u << i;
    return mask;
}

K32 UINT GetDriveTypeW(LPCWSTR root)
{
    WCHAR d;
    if (!root) { WCHAR cd[8]; GetCurrentDirectoryW(8, cd); d = cd[0]; }
    else d = root[0];
    if (d >= 'a' && d <= 'z') d -= 32;
    if (d < 'A' || d > 'Z' || !drive_exists(d)) return 1;   /* DRIVE_NO_ROOT_DIR */
    return 3;                                              /* DRIVE_FIXED */
}

K32 UINT GetDriveTypeA(LPCSTR root)
{
    WCHAR w[4] = { root ? (WCHAR)(uint8_t)root[0] : 0, ':', '\\', 0 };
    return GetDriveTypeW(root ? w : NULL);
}

NTSTATUS k32_open(LPCWSTR dos, ACCESS_MASK access, ULONG options, HANDLE *out);

K32 BOOL GetVolumeInformationW(LPCWSTR root, LPWSTR name, DWORD name_size, LPDWORD serial, LPDWORD max_comp,
                               LPDWORD fs_flags, LPWSTR fs_name, DWORD fs_name_size)
{
    HANDLE h;
    NTSTATUS st = k32_open(root ? root : u"\\", 0x80, FILE_DIRECTORY_FILE, &h);
    if (!NT_SUCCESS(st)) return k32_fail(st);
    IO_STATUS_BLOCK iosb;
    uint8_t vol[128], attr[128];
    memset(vol, 0, sizeof vol);
    memset(attr, 0, sizeof attr);
    NtQueryVolumeInformationFile(h, &iosb, vol, sizeof vol, FileFsVolumeInformation);
    NtQueryVolumeInformationFile(h, &iosb, attr, sizeof attr, FileFsAttributeInformation);
    NtClose(h);
    if (serial) *serial = *(ULONG *)(vol + 8);
    if (name && name_size) out_w((WCHAR *)(vol + 18), *(ULONG *)(vol + 12) / 2, name, name_size);
    if (max_comp) *max_comp = *(ULONG *)(attr + 4);
    if (fs_flags) *fs_flags = *(ULONG *)attr;
    if (fs_name && fs_name_size) out_w((WCHAR *)(attr + 12), *(ULONG *)(attr + 8) / 2, fs_name, fs_name_size);
    return TRUE;
}

K32 BOOL GetDiskFreeSpaceExW(LPCWSTR dir, LARGE_INTEGER *avail, LARGE_INTEGER *total, LARGE_INTEGER *free_bytes)
{
    HANDLE h;
    NTSTATUS st = k32_open(dir ? dir : u".", 0x80, FILE_DIRECTORY_FILE, &h);
    if (!NT_SUCCESS(st)) return k32_fail(st);
    IO_STATUS_BLOCK iosb;
    int64_t q[4];
    st = NtQueryVolumeInformationFile(h, &iosb, q, sizeof q, FileFsFullSizeInformation);
    NtClose(h);
    if (!NT_SUCCESS(st)) return k32_fail(st);
    int64_t unit = (int64_t)((ULONG *)(q + 3))[0] * ((ULONG *)(q + 3))[1];
    if (total) total->QuadPart = q[0] * unit;
    if (avail) avail->QuadPart = q[1] * unit;
    if (free_bytes) free_bytes->QuadPart = q[2] * unit;
    return TRUE;
}

K32 BOOL GetDiskFreeSpaceExA(LPCSTR dir, LARGE_INTEGER *avail, LARGE_INTEGER *total, LARGE_INTEGER *free_bytes)
{
    WCHAR *w = dir ? k32_a_to_w(dir) : NULL;
    if (dir && !w) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return FALSE; }
    BOOL r = GetDiskFreeSpaceExW(w, avail, total, free_bytes);
    if (w) k32_free(w);
    return r;
}
