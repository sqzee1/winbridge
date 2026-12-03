/* version.c - file version information: the RT_VERSION resource is read
 * straight from the PE file on disk, and VerQueryValueW walks its block
 * tree (VS_VERSIONINFO > StringFileInfo/VarFileInfo > ... > values).
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "wb/minidll.h"

IMPORT HANDLE CreateFileW(LPCWSTR, DWORD, DWORD, LPVOID, DWORD, DWORD, HANDLE);
IMPORT BOOL   ReadFile(HANDLE, LPVOID, DWORD, LPDWORD, LPVOID);
IMPORT BOOL   GetFileSizeEx(HANDLE, LONGLONG *);
IMPORT BOOL   CloseHandle(HANDLE);

#ifndef FILE_SHARE_WRITE
#define FILE_SHARE_WRITE      2
#endif
#ifndef FILE_SHARE_DELETE
#define FILE_SHARE_DELETE     4
#endif
#ifndef OPEN_EXISTING
#define OPEN_EXISTING         3
#endif
#define INVALID_HANDLE        ((HANDLE)(LONG_PTR)-1)
#define ERROR_INVALID_DATA    13
#define ERROR_INVALID_PARAMETER 87
#define ERROR_INSUFFICIENT_BUFFER 122
#define ERROR_BAD_EXE_FORMAT  193
#define ERROR_RESOURCE_DATA_NOT_FOUND 1812
#define ERROR_RESOURCE_TYPE_NOT_FOUND 1813
#define RT_VERSION 16

static uint16_t rd16(const BYTE *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t rd32(const BYTE *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/* the whole file in a heap block */
static BYTE *read_file(LPCWSTR name, SIZE_T *size)
{
    HANDLE h = CreateFileW(name, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE) return NULL;
    LONGLONG len = 0;
    BYTE *buf = NULL;
    if (GetFileSizeEx(h, &len) && len > 64 && len < 0x40000000 && (buf = heap_alloc((SIZE_T)len))) {
        DWORD got = 0;
        if (!ReadFile(h, buf, (DWORD)len, &got, NULL) || got != (DWORD)len) {
            heap_free(buf);
            buf = NULL;
            SetLastError(ERROR_INVALID_DATA);
        }
    } else if (!buf) {
        SetLastError(ERROR_BAD_EXE_FORMAT);
    }
    CloseHandle(h);
    *size = (SIZE_T)len;
    return buf;
}

/* first entry of a resource directory level, optionally matching an id */
static int res_entry(const BYTE *res, SIZE_T res_size, uint32_t dir, int want_id, uint32_t id, uint32_t *out)
{
    if (dir + 16 > res_size) return 0;
    unsigned count = rd16(res + dir + 12) + rd16(res + dir + 14);
    for (unsigned i = 0; i < count; i++) {
        uint32_t e = dir + 16 + i * 8;
        if (e + 8 > res_size) return 0;
        uint32_t name = rd32(res + e);
        if (want_id && (name & 0x80000000u || name != id)) continue;
        *out = rd32(res + e + 4);
        return 1;
    }
    return 0;
}

/* the RT_VERSION data of a PE file: points into file, sets *len */
static const BYTE *find_version(const BYTE *file, SIZE_T size, DWORD *len)
{
    if (size < 64 || rd16(file) != 0x5A4D) return NULL;
    uint32_t pe = rd32(file + 0x3C);
    if (pe > size - 24 || rd32(file + pe) != 0x00004550) return NULL;
    unsigned nsec = rd16(file + pe + 6), optsize = rd16(file + pe + 20);
    uint32_t opt = pe + 24;
    if (opt + optsize > size) return NULL;
    unsigned magic = rd16(file + opt);
    uint32_t ndirs_off = magic == 0x20B ? 108 : 92, dirs_off = magic == 0x20B ? 112 : 96;
    if (dirs_off + 3 * 8 > optsize || rd32(file + opt + ndirs_off) < 3) return NULL;
    uint32_t res_rva = rd32(file + opt + dirs_off + 16), res_len = rd32(file + opt + dirs_off + 20);
    if (!res_rva || !res_len) return NULL;

    /* the section holding the resource directory */
    uint32_t sec = opt + optsize, base_rva = 0, base_off = 0, sec_len = 0;
    for (unsigned i = 0; i < nsec; i++, sec += 40) {
        if (sec + 40 > size) return NULL;
        uint32_t va = rd32(file + sec + 12), raw = rd32(file + sec + 16), off = rd32(file + sec + 20);
        uint32_t vs = rd32(file + sec + 8);
        if (res_rva >= va && res_rva < va + (vs > raw ? vs : raw)) { base_rva = va; base_off = off; sec_len = raw; break; }
    }
    if (!sec_len || base_off + sec_len > size) return NULL;
    const BYTE *sbase = file + base_off;                 /* rva base_rva */
    uint32_t rstart = res_rva - base_rva;
    if (rstart >= sec_len) return NULL;
    const BYTE *res = sbase + rstart;
    SIZE_T res_size = sec_len - rstart;

    uint32_t e;
    if (!res_entry(res, res_size, 0, 1, RT_VERSION, &e) || !(e & 0x80000000u)) return NULL;
    if (!res_entry(res, res_size, e & 0x7FFFFFFF, 0, 0, &e) || !(e & 0x80000000u)) return NULL;     /* name */
    if (!res_entry(res, res_size, e & 0x7FFFFFFF, 0, 0, &e) || (e & 0x80000000u)) return NULL;      /* language */
    if (e + 16 > res_size) return NULL;
    uint32_t data_rva = rd32(res + e), data_len = rd32(res + e + 4);
    if (data_rva < base_rva || data_rva - base_rva + (SIZE_T)data_len > sec_len) return NULL;
    *len = data_len;
    return sbase + (data_rva - base_rva);
}

IMPORT HMODULE GetModuleHandleW(LPCWSTR);
IMPORT DWORD   GetModuleFileNameW(HMODULE, LPWSTR, DWORD);

/* A bare name is searched like LoadLibraryEx(LOAD_LIBRARY_AS_DATAFILE)
 * does: a module already loaded under that name, then system32, then
 * the name as given (current directory). */
static BYTE *read_named(LPCWSTR name, SIZE_T *size)
{
    int bare = 1;
    for (LPCWSTR p = name; *p; p++) if (*p == '\\' || *p == '/' || *p == ':') bare = 0;
    if (bare) {
        WCHAR path[300];
        HMODULE m = GetModuleHandleW(name);
        DWORD n = m ? GetModuleFileNameW(m, path, 300) : 0;
        BYTE *f;
        if (n && n < 300 && (f = read_file(path, size))) return f;
        static const WCHAR sys[] = u"C:\\windows\\system32\\";
        SIZE_T k = 0, j = 0;
        for (; sys[k]; k++) path[k] = sys[k];
        for (; name[j] && k + 1 < 300; j++, k++) path[k] = name[j];
        path[k] = 0;
        if (!name[j] && (f = read_file(path, size))) return f;
    }
    return read_file(name, size);
}

static const BYTE *load_version(LPCWSTR name, BYTE **file, DWORD *len)
{
    SIZE_T size;
    if (!name) { SetLastError(ERROR_INVALID_PARAMETER); return NULL; }
    if (!(*file = read_named(name, &size))) return NULL;
    const BYTE *v = find_version(*file, size, len);
    if (!v) {
        heap_free(*file);
        *file = NULL;
        SetLastError(ERROR_RESOURCE_TYPE_NOT_FOUND);
    }
    return v;
}

EXPORT DWORD GetFileVersionInfoSizeW(LPCWSTR name, LPDWORD handle)
{
    if (handle) *handle = 0;
    BYTE *file;
    DWORD len = 0;
    if (!load_version(name, &file, &len)) return 0;
    heap_free(file);
    SetLastError(0);
    return len;
}

EXPORT BOOL GetFileVersionInfoW(LPCWSTR name, DWORD handle, DWORD cap, LPVOID data)
{
    (void)handle;
    if (!data || !cap) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    BYTE *file;
    DWORD len = 0;
    const BYTE *v = load_version(name, &file, &len);
    if (!v) return FALSE;
    memcpy(data, v, len < cap ? len : cap);
    heap_free(file);
    return TRUE;
}

EXPORT DWORD GetFileVersionInfoSizeExW(DWORD flags, LPCWSTR name, LPDWORD handle)
{
    (void)flags;
    return GetFileVersionInfoSizeW(name, handle);
}

EXPORT BOOL GetFileVersionInfoExW(DWORD flags, LPCWSTR name, DWORD handle, DWORD cap, LPVOID data)
{
    (void)flags;
    return GetFileVersionInfoW(name, handle, cap, data);
}

/* ---------------- VerQueryValueW ---------------- */

/* a block: WORD wLength, WORD wValueLength, WORD wType, WCHAR szKey[],
 * pad to 4, the value, pad to 4, the child blocks */
struct block { const BYTE *p; unsigned len, vlen, type; const WCHAR *key; const BYTE *value, *children; };

static int parse_block(const BYTE *p, const BYTE *end, struct block *b)
{
    if (p + 6 > end) return 0;
    b->p = p;
    b->len = rd16(p);
    b->vlen = rd16(p + 2);
    b->type = rd16(p + 4);
    if (b->len < 6 || p + b->len > end) return 0;
    b->key = (const WCHAR *)(p + 6);
    const WCHAR *k = b->key;
    while ((const BYTE *)k + 2 <= p + b->len && *k) k++;
    const BYTE *v = (const BYTE *)(k + 1);
    v = p + ((v - p + 3) & ~3);
    b->value = v;
    unsigned vbytes = b->type == 1 ? b->vlen * 2 : b->vlen;
    const BYTE *c = v + vbytes;
    c = p + ((c - p + 3) & ~3);
    if (c > p + b->len) c = p + b->len;
    b->children = c;
    return 1;
}

static WCHAR fold(WCHAR c) { return c >= 'a' && c <= 'z' ? (WCHAR)(c - 32) : c; }

static int key_eq(const WCHAR *key, const WCHAR *name, SIZE_T n)
{
    for (SIZE_T i = 0; i < n; i++) if (fold(key[i]) != fold(name[i])) return 0;
    return key[n] == 0;
}

/* the block a path names ("\\", "\StringFileInfo\040904b0\FileVersion"...) */
static BOOL find_block(LPCVOID data, LPCWSTR sub, struct block *out)
{
    const BYTE *p = data;
    struct block b;
    if (!parse_block(p, p + rd16(p), &b)) return FALSE;
    const WCHAR *s = sub ? sub : L"";
    for (;;) {
        while (*s == '\\') s++;
        if (!*s) break;
        const WCHAR *e = s;
        while (*e && *e != '\\') e++;
        SIZE_T n = (SIZE_T)(e - s);
        const BYTE *c = b.children, *end = b.p + b.len;
        struct block child;
        int found = 0;
        while (c + 6 <= end && parse_block(c, end, &child)) {
            if (key_eq(child.key, s, n)) { found = 1; break; }
            c += (child.len + 3) & ~3u;
        }
        if (!found) {
            SetLastError(ERROR_RESOURCE_TYPE_NOT_FOUND);
            return FALSE;
        }
        b = child;
        s = e;
    }
    *out = b;
    return TRUE;
}

EXPORT BOOL VerQueryValueW(LPCVOID data, LPCWSTR sub, LPVOID *out, UINT *len)
{
    struct block b;
    if (!data || !out || !find_block(data, sub, &b)) return FALSE;
    *out = (LPVOID)b.value;
    if (len) *len = b.vlen;
    return b.vlen != 0;
}

/* ---------------- the ANSI versions ----------------
 * As on Windows, the A buffer is twice the resource: the block as it is,
 * then room where VerQueryValueA puts the ANSI copy of a string value (at
 * the same offset in the second half). */
IMPORT int MultiByteToWideChar(UINT, DWORD, LPCSTR, int, LPWSTR, int);
IMPORT int WideCharToMultiByte(UINT, DWORD, LPCWSTR, int, LPSTR, int, LPCSTR, LPBOOL);

static WCHAR *to_wide(LPCSTR s)
{
    if (!s) return NULL;
    int n = MultiByteToWideChar(0, 0, s, -1, NULL, 0);
    WCHAR *w = n > 0 ? heap_alloc((SIZE_T)n * sizeof(WCHAR)) : NULL;
    if (w) MultiByteToWideChar(0, 0, s, -1, w, n);
    return w;
}

EXPORT DWORD GetFileVersionInfoSizeA(LPCSTR name, LPDWORD handle)
{
    WCHAR *w = to_wide(name);
    DWORD len = w ? GetFileVersionInfoSizeW(w, handle) : 0;
    heap_free(w);
    return len * 2;
}

EXPORT DWORD GetFileVersionInfoSizeExA(DWORD flags, LPCSTR name, LPDWORD handle)
{
    (void)flags;
    return GetFileVersionInfoSizeA(name, handle);
}

EXPORT BOOL GetFileVersionInfoA(LPCSTR name, DWORD handle, DWORD cap, LPVOID data)
{
    WCHAR *w = to_wide(name);
    BOOL ok = w && GetFileVersionInfoW(w, handle, cap, data);
    heap_free(w);
    return ok;
}

EXPORT BOOL GetFileVersionInfoExA(DWORD flags, LPCSTR name, DWORD handle, DWORD cap, LPVOID data)
{
    (void)flags;
    return GetFileVersionInfoA(name, handle, cap, data);
}

EXPORT BOOL VerQueryValueA(LPCVOID data, LPCSTR sub, LPVOID *out, UINT *len)
{
    if (!data || !out) return FALSE;
    WCHAR *w = to_wide(sub ? sub : "");
    struct block b;
    BOOL ok = w && find_block(data, w, &b) && b.vlen;
    heap_free(w);
    if (!ok) return FALSE;
    const BYTE *base = data;
    UINT n = b.vlen;
    *out = (LPVOID)b.value;
    if (b.type == 1) {             /* text: its ANSI copy in the second half */
        char *a = (char *)base + rd16(base) + (b.value - base);
        int m = WideCharToMultiByte(0, 0, (const WCHAR *)b.value, (int)n, a, (int)n * 2, NULL, NULL);
        *out = a;
        n = m > 0 ? (UINT)m : 0;
    }
    if (len) *len = n;
    return TRUE;
}
