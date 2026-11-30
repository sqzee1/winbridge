/* resource.c - resources of a mapped image: LdrFindResource_U and
 * LdrAccessResource, the base of kernel32's FindResource/LoadResource.
 *
 * The resource directory is a three-level tree: type, name, language.
 * Each level is a directory of named entries (UTF-16 counted strings,
 * compared without case, sorted first) and id entries. A path element
 * below 0x10000 is an id, anything else a pointer to a NUL-terminated
 * name. The language level falls back as Windows does: the exact id,
 * then the neutral language (0), then English US (0x409), then the first
 * entry.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "ntdll.h"
#include "wb/pe.h"

#define STATUS_RESOURCE_DATA_NOT_FOUND  ((NTSTATUS)0xC0000089)
#define STATUS_RESOURCE_TYPE_NOT_FOUND  ((NTSTATUS)0xC000008A)
#define STATUS_RESOURCE_NAME_NOT_FOUND  ((NTSTATUS)0xC000008B)
#define STATUS_RESOURCE_LANG_NOT_FOUND  ((NTSTATUS)0xC0000204)

typedef struct {
    uint32_t Characteristics, TimeDateStamp;
    uint16_t MajorVersion, MinorVersion;
    uint16_t NumberOfNamedEntries, NumberOfIdEntries;
} res_dir;

typedef struct { uint32_t Name, OffsetToData; } res_entry;

typedef struct { uint32_t OffsetToData, Size, CodePage, Reserved; } res_data;

static const res_dir *resource_root(PVOID base, ULONG *size)
{
    const uint8_t *b = base;
    if (!b || *(const uint16_t *)b != 0x5A4D) return NULL;
    const pe_nt_headers64 *nt = (const pe_nt_headers64 *)(b + *(const uint32_t *)(b + 0x3C));
    if (nt->Signature != 0x00004550 || nt->OptionalHeader.NumberOfRvaAndSizes <= 2) return NULL;
    const pe_data_dir *d = &nt->OptionalHeader.DataDirectory[2];
    if (!d->VirtualAddress || !d->Size) return NULL;
    *size = d->Size;
    return (const res_dir *)(b + d->VirtualAddress);
}

static int name_eq(const res_dir *root, uint32_t off, const WCHAR *name)
{
    const uint16_t *s = (const uint16_t *)((const uint8_t *)root + off);
    unsigned n = s[0];
    for (unsigned i = 0; i < n; i++)
        if (!name[i] || RtlUpcaseUnicodeChar(s[1 + i]) != RtlUpcaseUnicodeChar(name[i])) return 0;
    return name[n] == 0;
}

/* the entry for `key` (an id below 0x10000 or a name) in one directory */
static const res_entry *dir_find(const res_dir *root, const res_dir *dir, ULONG_PTR key)
{
    const res_entry *e = (const res_entry *)(dir + 1);
    unsigned named = dir->NumberOfNamedEntries, ids = dir->NumberOfIdEntries;
    if (key >> 16) {
        for (unsigned i = 0; i < named; i++)
            if ((e[i].Name & 0x80000000u) && name_eq(root, e[i].Name & 0x7FFFFFFF, (const WCHAR *)key)) return &e[i];
        return NULL;
    }
    for (unsigned i = named; i < named + ids; i++)
        if (!(e[i].Name & 0x80000000u) && e[i].Name == key) return &e[i];
    return NULL;
}

static const res_entry *lang_find(const res_dir *root, const res_dir *dir, ULONG_PTR lang)
{
    const res_entry *e = dir_find(root, dir, lang);
    if (!e) e = dir_find(root, dir, 0);
    if (!e) e = dir_find(root, dir, 0x409);
    if (!e && dir->NumberOfNamedEntries + dir->NumberOfIdEntries) e = (const res_entry *)(dir + 1);
    return e;
}

/* path[0] type, path[1] name, path[2] language; level 3 gives the data entry */
NTSTATUS LdrFindResource_U(PVOID base, const ULONG_PTR *path, ULONG level, PVOID *entry)
{
    static const NTSTATUS missing[3] = { STATUS_RESOURCE_TYPE_NOT_FOUND, STATUS_RESOURCE_NAME_NOT_FOUND,
                                         STATUS_RESOURCE_LANG_NOT_FOUND };
    ULONG size;
    const res_dir *root = resource_root(base, &size);
    if (!entry || !path || level != 3) return STATUS_INVALID_PARAMETER;
    if (!root) return STATUS_RESOURCE_DATA_NOT_FOUND;
    const res_dir *dir = root;
    for (ULONG i = 0; i < 3; i++) {
        const res_entry *e = i == 2 ? lang_find(root, dir, path[2]) : dir_find(root, dir, path[i]);
        if (!e) return missing[i];
        uint32_t off = e->OffsetToData;
        if (i < 2) {
            if (!(off & 0x80000000u) || (off & 0x7FFFFFFF) >= size) return missing[i];
            dir = (const res_dir *)((const uint8_t *)root + (off & 0x7FFFFFFF));
        } else {
            if ((off & 0x80000000u) || off >= size) return STATUS_RESOURCE_DATA_NOT_FOUND;
            *entry = (PVOID)((const uint8_t *)root + off);
        }
    }
    return STATUS_SUCCESS;
}

NTSTATUS LdrAccessResource(PVOID base, PVOID entry, PVOID *ptr, PULONG size)
{
    const res_data *d = entry;
    if (!base || !d) return STATUS_INVALID_PARAMETER;
    if (ptr) *ptr = (uint8_t *)base + d->OffsetToData;
    if (size) *size = d->Size;
    return STATUS_SUCCESS;
}
