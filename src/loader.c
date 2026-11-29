/* loader.c - PE32+ image loader (phase 1).
 *
 * Steps, in the same order the NT loader uses them:
 *   1. read + validate headers
 *   2. reserve SizeOfImage (at ImageBase if possible)
 *   3. copy headers and sections
 *   4. apply base relocations when not at ImageBase
 *   5. bind imports against WinBridge's built-in DLLs
 *   6. apply per-section page protections
 */
#define _GNU_SOURCE
#include "loader.h"
#include "pe.h"
#include "win32/exports.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define ERR(...) do { fprintf(stderr, "winbridge: " __VA_ARGS__); fputc('\n', stderr); } while (0)

static long page_size(void)
{
    static long ps;
    if (!ps) ps = sysconf(_SC_PAGESIZE);
    return ps;
}

/* Is [rva, rva+len) inside the mapped image? */
static int rva_ok(const wb_image *img, uint64_t rva, uint64_t len)
{
    return rva <= img->size && len <= img->size - rva;
}

static void *rva_ptr(const wb_image *img, uint64_t rva)
{
    return img->base + rva;
}

static int read_file(const char *path, uint8_t **data, size_t *len)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) { ERR("%s: %s", path, strerror(errno)); return -1; }

    struct stat st;
    if (fstat(fd, &st) < 0 || st.st_size <= 0) {
        ERR("%s: cannot stat or empty file", path);
        close(fd);
        return -1;
    }

    uint8_t *buf = malloc((size_t)st.st_size);
    if (!buf) { close(fd); ERR("out of memory"); return -1; }

    size_t got = 0;
    while (got < (size_t)st.st_size) {
        ssize_t n = read(fd, buf + got, (size_t)st.st_size - got);
        if (n <= 0) { ERR("%s: read failed", path); free(buf); close(fd); return -1; }
        got += (size_t)n;
    }
    close(fd);
    *data = buf;
    *len = got;
    return 0;
}

static int apply_relocations(wb_image *img, const pe_nt_headers64 *nt)
{
    int64_t delta = (int64_t)((uint64_t)img->base - img->pref_base);
    if (delta == 0) return 0;

    if (nt->FileHeader.Characteristics & PE_FILE_RELOCS_STRIPPED) {
        ERR("image has no relocations and could not be mapped at 0x%llx",
            (unsigned long long)img->pref_base);
        return -1;
    }

    const pe_data_dir *dir = &nt->OptionalHeader.DataDirectory[PE_DIR_BASERELOC];
    if (!dir->VirtualAddress || !dir->Size) return 0;
    if (!rva_ok(img, dir->VirtualAddress, dir->Size)) { ERR("bad reloc directory"); return -1; }

    uint32_t off = 0;
    while (off + sizeof(pe_base_reloc) <= dir->Size) {
        const pe_base_reloc *blk = rva_ptr(img, dir->VirtualAddress + off);
        if (blk->SizeOfBlock < sizeof(pe_base_reloc) || off + blk->SizeOfBlock > dir->Size) {
            ERR("corrupt reloc block at +0x%x", off);
            return -1;
        }
        const uint16_t *e = (const uint16_t *)(blk + 1);
        size_t count = (blk->SizeOfBlock - sizeof(pe_base_reloc)) / 2;

        for (size_t i = 0; i < count; i++) {
            unsigned type = e[i] >> 12;
            uint64_t rva = (uint64_t)blk->VirtualAddress + (e[i] & 0x0FFF);
            switch (type) {
            case PE_REL_BASED_ABSOLUTE:
                break;
            case PE_REL_BASED_DIR64:
                if (!rva_ok(img, rva, 8)) { ERR("reloc out of image"); return -1; }
                *(uint64_t *)rva_ptr(img, rva) += (uint64_t)delta;
                break;
            case PE_REL_BASED_HIGHLOW:
                if (!rva_ok(img, rva, 4)) { ERR("reloc out of image"); return -1; }
                *(uint32_t *)rva_ptr(img, rva) += (uint32_t)delta;
                break;
            default:
                ERR("unsupported relocation type %u", type);
                return -1;
            }
        }
        off += blk->SizeOfBlock;
    }
    return 0;
}

static int bind_imports(wb_image *img, const pe_nt_headers64 *nt)
{
    const pe_data_dir *dir = &nt->OptionalHeader.DataDirectory[PE_DIR_IMPORT];
    if (!dir->VirtualAddress || !dir->Size) return 0;

    int missing = 0;
    for (uint32_t off = 0;; off += sizeof(pe_import_descriptor)) {
        if (!rva_ok(img, (uint64_t)dir->VirtualAddress + off, sizeof(pe_import_descriptor))) {
            ERR("import directory overruns image");
            return -1;
        }
        const pe_import_descriptor *d = rva_ptr(img, dir->VirtualAddress + off);
        if (!d->Name && !d->FirstThunk) break;

        if (!rva_ok(img, d->Name, 1)) { ERR("bad import DLL name"); return -1; }
        const char *dll = rva_ptr(img, d->Name);

        uint32_t lookup_rva = d->OriginalFirstThunk ? d->OriginalFirstThunk : d->FirstThunk;
        for (uint32_t i = 0;; i++) {
            uint64_t lrva = (uint64_t)lookup_rva + i * 8ULL;
            uint64_t irva = (uint64_t)d->FirstThunk + i * 8ULL;
            if (!rva_ok(img, lrva, 8) || !rva_ok(img, irva, 8)) { ERR("bad thunk"); return -1; }

            uint64_t entry = *(uint64_t *)rva_ptr(img, lrva);
            if (!entry) break;

            void *fn;
            char ord_name[32];
            const char *name;
            if (entry & PE_ORDINAL_FLAG64) {
                snprintf(ord_name, sizeof ord_name, "#%u", (unsigned)(entry & 0xFFFF));
                name = ord_name;
                fn = wb_resolve_ordinal(dll, (uint16_t)(entry & 0xFFFF));
            } else {
                uint64_t hint_rva = entry & 0x7FFFFFFF;
                if (!rva_ok(img, hint_rva, 3)) { ERR("bad hint/name"); return -1; }
                name = (const char *)rva_ptr(img, hint_rva + 2);
                fn = wb_resolve(dll, name);
            }

            if (!fn) {
                ERR("unresolved import %s!%s", dll, name);
                missing++;
                fn = wb_unimplemented_stub();
            }
            *(void **)rva_ptr(img, irva) = fn;
        }
    }

    if (missing) {
        ERR("%d import(s) not implemented yet", missing);
        if (!getenv("WB_ALLOW_MISSING")) return -1;
        ERR("WB_ALLOW_MISSING set: continuing, calls will abort");
    }
    return 0;
}

static int section_prot(uint32_t ch)
{
    int p = 0;
    if (ch & PE_SCN_MEM_READ)    p |= PROT_READ;
    if (ch & PE_SCN_MEM_WRITE)   p |= PROT_WRITE;
    if (ch & PE_SCN_MEM_EXECUTE) p |= PROT_EXEC;
    return p;
}

int wb_pe_load(const char *path, wb_image *out)
{
    uint8_t *file = NULL;
    size_t flen = 0;
    if (read_file(path, &file, &flen) < 0) return -1;

    int rc = -1;
    wb_image img = {0};

    /* ---- 1. headers ---- */
    if (flen < sizeof(pe_dos_header)) { ERR("file too small"); goto out; }
    const pe_dos_header *dos = (const pe_dos_header *)file;
    if (dos->e_magic != PE_DOS_MAGIC) { ERR("not an MZ executable"); goto out; }
    if (dos->e_lfanew < 0 || (uint64_t)dos->e_lfanew + sizeof(pe_nt_headers64) > flen) {
        ERR("bad e_lfanew"); goto out;
    }

    const pe_nt_headers64 *nt = (const pe_nt_headers64 *)(file + dos->e_lfanew);
    if (nt->Signature != PE_NT_SIGNATURE) { ERR("missing PE signature"); goto out; }
    if (nt->FileHeader.Machine != PE_MACHINE_AMD64) {
        ERR("machine 0x%04x not supported (only x86-64)", nt->FileHeader.Machine); goto out;
    }
    if (nt->OptionalHeader.Magic != PE_OPT_MAGIC_PE32P) { ERR("not PE32+"); goto out; }

    const pe_optional_header64 *oh = &nt->OptionalHeader;
    uint64_t sec_off = (uint64_t)dos->e_lfanew + 4 + sizeof(pe_file_header)
                     + nt->FileHeader.SizeOfOptionalHeader;
    uint16_t nsec = nt->FileHeader.NumberOfSections;
    if (sec_off + (uint64_t)nsec * sizeof(pe_section_header) > flen) {
        ERR("section table out of file"); goto out;
    }
    const pe_section_header *sec = (const pe_section_header *)(file + sec_off);

    if (oh->SizeOfImage == 0 || oh->SizeOfHeaders > oh->SizeOfImage || oh->SizeOfHeaders > flen) {
        ERR("bad SizeOfImage/SizeOfHeaders"); goto out;
    }

    /* ---- 2. reserve address space ---- */
    img.pref_base = oh->ImageBase;
    img.size = oh->SizeOfImage;
    img.stack_reserve = oh->SizeOfStackReserve;

    void *want = (void *)(uintptr_t)oh->ImageBase;
    void *m = MAP_FAILED;
    if (!getenv("WB_FORCE_RELOC")) /* test hook: always take the relocation path */
        m = mmap(want, img.size, PROT_READ | PROT_WRITE,
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (m == MAP_FAILED || m != want) {
        if (m != MAP_FAILED) munmap(m, img.size);
        m = mmap(NULL, img.size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (m == MAP_FAILED) { ERR("mmap: %s", strerror(errno)); goto out; }
    }
    img.base = m;

    /* ---- 3. copy headers + sections ---- */
    memcpy(img.base, file, oh->SizeOfHeaders);
    for (uint16_t i = 0; i < nsec; i++) {
        const pe_section_header *s = &sec[i];
        uint32_t vsize = s->VirtualSize ? s->VirtualSize : s->SizeOfRawData;
        if (!rva_ok(&img, s->VirtualAddress, vsize)) { ERR("section %.8s outside image", s->Name); goto fail; }
        uint32_t raw = s->SizeOfRawData < vsize ? s->SizeOfRawData : vsize;
        if (raw && !(s->Characteristics & PE_SCN_CNT_UNINIT_DATA)) {
            if ((uint64_t)s->PointerToRawData + raw > flen) { ERR("section %.8s data out of file", s->Name); goto fail; }
            memcpy(img.base + s->VirtualAddress, file + s->PointerToRawData, raw);
        }
        /* remainder stays zero (anonymous mapping) */
    }

    /* headers must stay readable for the rest of the loader: point nt into the mapped copy */
    nt = (const pe_nt_headers64 *)(img.base + dos->e_lfanew);
    sec = (const pe_section_header *)(img.base + sec_off);

    /* ---- 4. relocations ---- */
    if (apply_relocations(&img, nt) < 0) goto fail;

    /* ---- 5. imports ---- */
    if (bind_imports(&img, nt) < 0) goto fail;

    /* ---- 6. protections ---- */
    if (oh->SectionAlignment >= (uint32_t)page_size()) {
        long ps = page_size();
        mprotect(img.base, (oh->SizeOfHeaders + ps - 1) & ~(ps - 1), PROT_READ);
        for (uint16_t i = 0; i < nsec; i++) {
            uint32_t vsize = sec[i].VirtualSize ? sec[i].VirtualSize : sec[i].SizeOfRawData;
            size_t len = ((size_t)vsize + ps - 1) & ~(size_t)(ps - 1);
            if (len && mprotect(img.base + sec[i].VirtualAddress, len, section_prot(sec[i].Characteristics)) < 0) {
                ERR("mprotect %.8s: %s", sec[i].Name, strerror(errno));
                goto fail;
            }
        }
    } else {
        /* sub-page alignment: sections share pages, keep everything RWX */
        mprotect(img.base, img.size, PROT_READ | PROT_WRITE | PROT_EXEC);
    }

    if (!oh->AddressOfEntryPoint || !rva_ok(&img, oh->AddressOfEntryPoint, 1)) {
        ERR("bad entry point"); goto fail;
    }
    img.entry = img.base + oh->AddressOfEntryPoint;

    if (getenv("WB_DEBUG")) {
        fprintf(stderr, "winbridge: mapped %s at %p (preferred 0x%llx), %u sections, entry %p\n",
                path, (void *)img.base, (unsigned long long)img.pref_base, nsec, img.entry);
    }

    *out = img;
    rc = 0;
    goto out;

fail:
    munmap(img.base, img.size);
out:
    free(file);
    return rc;
}
