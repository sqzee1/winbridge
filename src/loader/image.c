/* image.c - PE32+ image mapping, the kernel half of loading.
 *
 *   1. read + validate headers
 *   2. reserve SizeOfImage (at ImageBase if possible)
 *   3. copy headers and sections from the file
 *   4. (bootstrap only) apply base relocations
 *   5. register as MEM_IMAGE with the memory manager, protect sections
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define _GNU_SOURCE
#include "image.h"
#include "wb/pe.h"
#include "wbcore/wbcore.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define HDR_MAX 0x10000

typedef struct {
    uint8_t *base;
    size_t   size;
} img;

static int rva_ok(const img *m, uint64_t rva, uint64_t len)
{
    return rva <= m->size && len <= m->size - rva;
}

static int read_at(int fd, void *buf, size_t len, off_t off)
{
    size_t got = 0;
    while (got < len) {
        ssize_t n = pread(fd, (char *)buf + got, len - got, off + (off_t)got);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        got += (size_t)n;
    }
    return 0;
}

/* Reads and validates headers into hdr (HDR_MAX bytes). Returns header pointers. */
static NTSTATUS load_headers(int fd, uint8_t *hdr, size_t *hdr_len,
                             const pe_nt_headers64 **nt_out, const pe_section_header **sec_out)
{
    ssize_t n = pread(fd, hdr, HDR_MAX, 0);
    if (n < (ssize_t)sizeof(pe_dos_header)) return STATUS_INVALID_IMAGE_FORMAT;
    *hdr_len = (size_t)n;

    const pe_dos_header *dos = (const pe_dos_header *)hdr;
    if (dos->e_magic != PE_DOS_MAGIC) return STATUS_INVALID_IMAGE_FORMAT;
    if (dos->e_lfanew < 0 || (uint64_t)dos->e_lfanew + sizeof(pe_nt_headers64) > (size_t)n)
        return STATUS_INVALID_IMAGE_FORMAT;

    const pe_nt_headers64 *nt = (const pe_nt_headers64 *)(hdr + dos->e_lfanew);
    if (nt->Signature != PE_NT_SIGNATURE || nt->FileHeader.Machine != PE_MACHINE_AMD64 ||
        nt->OptionalHeader.Magic != PE_OPT_MAGIC_PE32P)
        return STATUS_INVALID_IMAGE_FORMAT;

    const pe_optional_header64 *oh = &nt->OptionalHeader;
    uint64_t sec_off = (uint64_t)dos->e_lfanew + 4 + sizeof(pe_file_header) + nt->FileHeader.SizeOfOptionalHeader;
    uint64_t sec_end = sec_off + (uint64_t)nt->FileHeader.NumberOfSections * sizeof(pe_section_header);
    if (sec_end > (size_t)n || oh->SizeOfImage == 0 || oh->SizeOfHeaders > oh->SizeOfImage ||
        oh->SizeOfHeaders > (size_t)n || sec_end > oh->SizeOfHeaders)
        return STATUS_INVALID_IMAGE_FORMAT;

    *nt_out = nt;
    *sec_out = (const pe_section_header *)(hdr + sec_off);
    return STATUS_SUCCESS;
}

NTSTATUS wb_image_validate(int fd)
{
    uint8_t *hdr = malloc(HDR_MAX);
    if (!hdr) return STATUS_NO_MEMORY;
    size_t len;
    const pe_nt_headers64 *nt;
    const pe_section_header *sec;
    NTSTATUS st = load_headers(fd, hdr, &len, &nt, &sec);
    free(hdr);
    return st;
}

static int apply_relocations(img *m, const pe_nt_headers64 *nt, uint64_t pref_base)
{
    int64_t delta = (int64_t)((uint64_t)m->base - pref_base);
    if (delta == 0) return 0;
    if (nt->FileHeader.Characteristics & PE_FILE_RELOCS_STRIPPED) return -1;

    const pe_data_dir *dir = &nt->OptionalHeader.DataDirectory[PE_DIR_BASERELOC];
    if (!dir->VirtualAddress || !dir->Size) return 0;
    if (!rva_ok(m, dir->VirtualAddress, dir->Size)) return -1;

    uint32_t off = 0;
    while (off + sizeof(pe_base_reloc) <= dir->Size) {
        const pe_base_reloc *blk = (const pe_base_reloc *)(m->base + dir->VirtualAddress + off);
        if (blk->SizeOfBlock < sizeof(pe_base_reloc) || off + blk->SizeOfBlock > dir->Size) return -1;
        const uint16_t *e = (const uint16_t *)(blk + 1);
        size_t count = (blk->SizeOfBlock - sizeof(pe_base_reloc)) / 2;
        for (size_t i = 0; i < count; i++) {
            unsigned type = e[i] >> 12;
            uint64_t rva = (uint64_t)blk->VirtualAddress + (e[i] & 0x0FFF);
            if (type == PE_REL_BASED_ABSOLUTE) continue;
            if (type == PE_REL_BASED_DIR64 && rva_ok(m, rva, 8)) *(uint64_t *)(m->base + rva) += (uint64_t)delta;
            else if (type == PE_REL_BASED_HIGHLOW && rva_ok(m, rva, 4)) *(uint32_t *)(m->base + rva) += (uint32_t)delta;
            else return -1;
        }
        off += blk->SizeOfBlock;
    }
    return 0;
}

static ULONG section_win_prot(uint32_t ch)
{
    int r = !!(ch & PE_SCN_MEM_READ), w = !!(ch & PE_SCN_MEM_WRITE), x = !!(ch & PE_SCN_MEM_EXECUTE);
    if (x) return w ? PAGE_EXECUTE_READWRITE : (r ? PAGE_EXECUTE_READ : PAGE_EXECUTE);
    if (w) return PAGE_READWRITE;
    return r ? PAGE_READONLY : PAGE_NOACCESS;
}

NTSTATUS wb_image_map(int fd, int relocate_now, void **base_out, size_t *size_out)
{
    uint8_t *hdr = malloc(HDR_MAX);
    if (!hdr) return STATUS_NO_MEMORY;
    size_t hlen;
    const pe_nt_headers64 *nt;
    const pe_section_header *sec;
    NTSTATUS st = load_headers(fd, hdr, &hlen, &nt, &sec);
    if (!NT_SUCCESS(st)) { free(hdr); return st; }

    const pe_optional_header64 *oh = &nt->OptionalHeader;
    uint16_t nsec = nt->FileHeader.NumberOfSections;
    img m = { NULL, oh->SizeOfImage };

    /* ---- reserve ---- */
    void *want = (void *)(uintptr_t)oh->ImageBase;
    void *p = MAP_FAILED;
    if (!getenv("WB_FORCE_RELOC")) /* test hook: always take the relocation path */
        p = mmap(want, m.size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p == MAP_FAILED || p != want) {
        if (p != MAP_FAILED) munmap(p, m.size);
        p = mmap(NULL, m.size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) { free(hdr); return STATUS_NO_MEMORY; }
    }
    m.base = p;

    /* ---- copy ---- */
    memcpy(m.base, hdr, oh->SizeOfHeaders);
    for (uint16_t i = 0; i < nsec; i++) {
        const pe_section_header *s = &sec[i];
        uint32_t vsize = s->VirtualSize ? s->VirtualSize : s->SizeOfRawData;
        if (!rva_ok(&m, s->VirtualAddress, vsize)) { st = STATUS_INVALID_IMAGE_FORMAT; goto fail; }
        uint32_t raw = s->SizeOfRawData < vsize ? s->SizeOfRawData : vsize;
        if (raw && !(s->Characteristics & PE_SCN_CNT_UNINIT_DATA) &&
            read_at(fd, m.base + s->VirtualAddress, raw, (off_t)s->PointerToRawData) < 0) {
            st = STATUS_INVALID_IMAGE_FORMAT;
            goto fail;
        }
    }

    /* work from the mapped copy from here on */
    const pe_dos_header *dos = (const pe_dos_header *)m.base;
    nt = (const pe_nt_headers64 *)(m.base + dos->e_lfanew);
    oh = &nt->OptionalHeader;
    sec = (const pe_section_header *)((const uint8_t *)oh + nt->FileHeader.SizeOfOptionalHeader);
    int at_base = (uint64_t)m.base == oh->ImageBase;

    if (relocate_now && !at_base && apply_relocations(&m, nt, oh->ImageBase) < 0) {
        st = STATUS_INVALID_IMAGE_FORMAT;
        goto fail;
    }

    /* ---- register + protect ---- */
    wb_vm_register_image(m.base, m.size);
    long ps = sysconf(_SC_PAGESIZE);
    if (oh->SectionAlignment < (uint32_t)ps) {
        wb_vm_protect_range(m.base, m.size, PAGE_EXECUTE_READWRITE, NULL);
    } else {
        pe_section_header copy[96];
        if (nsec > 96) { st = STATUS_INVALID_IMAGE_FORMAT; goto fail; }
        memcpy(copy, sec, nsec * sizeof *sec);
        wb_vm_protect_range(m.base, oh->SizeOfHeaders, PAGE_READONLY, NULL);
        for (uint16_t i = 0; i < nsec; i++) {
            uint32_t vsize = copy[i].VirtualSize ? copy[i].VirtualSize : copy[i].SizeOfRawData;
            if (vsize) wb_vm_protect_range(m.base + copy[i].VirtualAddress, vsize,
                                           section_win_prot(copy[i].Characteristics), NULL);
        }
    }

    if (getenv("WB_DEBUG"))
        fprintf(stderr, "winbridge: mapped image at %p (preferred 0x%llx), %u sections\n",
                (void *)m.base, (unsigned long long)oh->ImageBase, nsec);

    free(hdr);
    *base_out = m.base;
    *size_out = m.size;
    return (at_base || relocate_now) ? STATUS_SUCCESS : STATUS_IMAGE_NOT_AT_BASE;

fail:
    munmap(m.base, m.size);
    free(hdr);
    return st;
}

void *wb_image_export(void *base, const char *name)
{
    uint8_t *b = base;
    const pe_dos_header *dos = (const pe_dos_header *)b;
    const pe_nt_headers64 *nt = (const pe_nt_headers64 *)(b + dos->e_lfanew);
    img m = { b, nt->OptionalHeader.SizeOfImage };
    const pe_data_dir *dir = &nt->OptionalHeader.DataDirectory[PE_DIR_EXPORT];
    if (!dir->VirtualAddress || !rva_ok(&m, dir->VirtualAddress, sizeof(pe_export_directory))) return NULL;
    const pe_export_directory *ed = (const pe_export_directory *)(b + dir->VirtualAddress);
    const uint32_t *funcs = (const uint32_t *)(b + ed->AddressOfFunctions);
    const uint32_t *names = (const uint32_t *)(b + ed->AddressOfNames);
    const uint16_t *ords = (const uint16_t *)(b + ed->AddressOfNameOrdinals);
    for (uint32_t i = 0; i < ed->NumberOfNames; i++)
        if (strcmp((const char *)(b + names[i]), name) == 0 && ords[i] < ed->NumberOfFunctions)
            return b + funcs[ords[i]];
    return NULL;
}
