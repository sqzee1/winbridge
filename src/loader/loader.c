/* loader.c - PE32+ image loader (bootstrap).
 *
 * For each image, in the same order the NT loader uses:
 *   1. read + validate headers
 *   2. reserve SizeOfImage (at ImageBase if possible)
 *   3. copy headers and sections
 *   4. apply base relocations when not at ImageBase
 *   5. register with the memory manager, then bind imports
 *      (loaded modules -> WinBridge PE DLLs on disk -> host built-ins)
 *   6. apply per-section page protections
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define _GNU_SOURCE
#include "loader.h"
#include "pe.h"
#include "win32/exports.h"
#include "wbcore/wbcore.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define ERR(...) do { fprintf(stderr, "winbridge: " __VA_ARGS__); fputc('\n', stderr); } while (0)

static wb_module *modules;
static int missing_imports;

/* ------------------------------------------------------------------ */

static int rva_ok(const wb_module *m, uint64_t rva, uint64_t len)
{
    return rva <= m->size && len <= m->size - rva;
}

static void *rva_ptr(const wb_module *m, uint64_t rva)
{
    return m->base + rva;
}

static const pe_nt_headers64 *nt_of(const wb_module *m)
{
    return (const pe_nt_headers64 *)(m->base + m->nt_offset);
}

/* "KERNEL32" / "kernel32.DLL" -> "kernel32.dll" */
static void normalize_name(const char *in, char *out, size_t n)
{
    const char *slash = strrchr(in, '/');
    if (slash) in = slash + 1;
    size_t i = 0;
    for (; in[i] && i + 1 < n; i++) out[i] = (char)tolower((unsigned char)in[i]);
    out[i] = '\0';
    if (!strchr(out, '.') && i + 4 < n) strcat(out, ".dll");
}

static const char *builtin_dir(void)
{
    static char dir[PATH_MAX];
    if (dir[0]) return dir;
    const char *env = getenv("WB_DLL_PATH");
    if (env) {
        snprintf(dir, sizeof dir, "%s", env);
        return dir;
    }
    char exe[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n <= 0) { snprintf(dir, sizeof dir, "."); return dir; }
    exe[n] = '\0';
    snprintf(dir, sizeof dir, "%s/lib/x86_64-windows", dirname(exe));
    return dir;
}

static int read_file(const char *path, uint8_t **data, size_t *len)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;

    struct stat st;
    if (fstat(fd, &st) < 0 || st.st_size <= 0) { close(fd); errno = EINVAL; return -1; }

    uint8_t *buf = malloc((size_t)st.st_size);
    if (!buf) { close(fd); return -1; }

    size_t got = 0;
    while (got < (size_t)st.st_size) {
        ssize_t n = read(fd, buf + got, (size_t)st.st_size - got);
        if (n <= 0) { free(buf); close(fd); errno = EIO; return -1; }
        got += (size_t)n;
    }
    close(fd);
    *data = buf;
    *len = got;
    return 0;
}

/* ------------------------------------------------------------------ */
/* exports                                                             */

static void *resolve_import(const char *dll, const char *name, uint32_t ordinal, int depth);

void *wb_module_export(wb_module *m, const char *name, uint32_t ordinal)
{
    const pe_data_dir *dir = &nt_of(m)->OptionalHeader.DataDirectory[PE_DIR_EXPORT];
    if (!dir->VirtualAddress || !rva_ok(m, dir->VirtualAddress, sizeof(pe_export_directory))) return NULL;
    const pe_export_directory *ed = rva_ptr(m, dir->VirtualAddress);

    if (!rva_ok(m, ed->AddressOfFunctions, (uint64_t)ed->NumberOfFunctions * 4) ||
        !rva_ok(m, ed->AddressOfNames, (uint64_t)ed->NumberOfNames * 4) ||
        !rva_ok(m, ed->AddressOfNameOrdinals, (uint64_t)ed->NumberOfNames * 2))
        return NULL;

    const uint32_t *funcs = rva_ptr(m, ed->AddressOfFunctions);
    const uint32_t *names = rva_ptr(m, ed->AddressOfNames);
    const uint16_t *ords  = rva_ptr(m, ed->AddressOfNameOrdinals);

    uint32_t index;
    if (name) {
        /* names are sorted (lexical, case-sensitive): binary search */
        uint32_t lo = 0, hi = ed->NumberOfNames;
        for (;;) {
            if (lo >= hi) return NULL;
            uint32_t mid = (lo + hi) / 2;
            if (!rva_ok(m, names[mid], 1)) return NULL;
            int c = strcmp(name, (const char *)rva_ptr(m, names[mid]));
            if (c == 0) { index = ords[mid]; break; }
            if (c < 0) hi = mid; else lo = mid + 1;
        }
    } else {
        if (ordinal < ed->Base) return NULL;
        index = ordinal - ed->Base;
    }
    if (index >= ed->NumberOfFunctions || !funcs[index]) return NULL;

    uint32_t rva = funcs[index];
    if (rva >= dir->VirtualAddress && rva < dir->VirtualAddress + dir->Size) {
        /* forwarder: "OTHERDLL.Function" or "OTHERDLL.#123" */
        const char *fwd = rva_ptr(m, rva);
        const char *dot = strrchr(fwd, '.');
        if (!dot || dot == fwd) return NULL;
        char dll[64];
        size_t n = (size_t)(dot - fwd);
        if (n >= sizeof dll - 4) return NULL;
        memcpy(dll, fwd, n);
        dll[n] = '\0';
        if (dot[1] == '#')
            return resolve_import(dll, NULL, (uint32_t)strtoul(dot + 2, NULL, 10), 1);
        return resolve_import(dll, dot + 1, 0, 1);
    }
    if (!rva_ok(m, rva, 1)) return NULL;
    return rva_ptr(m, rva);
}

wb_module *wb_find_module(const char *name)
{
    char norm[64];
    normalize_name(name, norm, sizeof norm);
    for (wb_module *m = modules; m; m = m->next)
        if (strcmp(m->name, norm) == 0) return m;
    return NULL;
}

static void *resolve_import(const char *dll, const char *name, uint32_t ordinal, int depth)
{
    if (depth > 16) return NULL; /* forwarder loop */

    wb_module *m = wb_find_module(dll);
    if (!m) {
        char norm[64], path[PATH_MAX + 80];
        normalize_name(dll, norm, sizeof norm);
        snprintf(path, sizeof path, "%s/%s", builtin_dir(), norm);
        if (access(path, R_OK) == 0) m = wb_load_dll(norm);
    }
    if (m) return wb_module_export(m, name, ordinal);

    /* host built-ins (phase 2: kernel32 lives here until it becomes a PE DLL) */
    return name ? wb_resolve(dll, name) : wb_resolve_ordinal(dll, (uint16_t)ordinal);
}

/* ------------------------------------------------------------------ */
/* mapping                                                             */

static int apply_relocations(wb_module *m)
{
    const pe_nt_headers64 *nt = nt_of(m);
    int64_t delta = (int64_t)((uint64_t)m->base - m->pref_base);
    if (delta == 0) return 0;

    if (nt->FileHeader.Characteristics & PE_FILE_RELOCS_STRIPPED) {
        ERR("%s: no relocations and could not be mapped at 0x%llx", m->name, (unsigned long long)m->pref_base);
        return -1;
    }

    const pe_data_dir *dir = &nt->OptionalHeader.DataDirectory[PE_DIR_BASERELOC];
    if (!dir->VirtualAddress || !dir->Size) return 0;
    if (!rva_ok(m, dir->VirtualAddress, dir->Size)) { ERR("%s: bad reloc directory", m->name); return -1; }

    uint32_t off = 0;
    while (off + sizeof(pe_base_reloc) <= dir->Size) {
        const pe_base_reloc *blk = rva_ptr(m, dir->VirtualAddress + off);
        if (blk->SizeOfBlock < sizeof(pe_base_reloc) || off + blk->SizeOfBlock > dir->Size) {
            ERR("%s: corrupt reloc block at +0x%x", m->name, off);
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
                if (!rva_ok(m, rva, 8)) { ERR("%s: reloc out of image", m->name); return -1; }
                *(uint64_t *)rva_ptr(m, rva) += (uint64_t)delta;
                break;
            case PE_REL_BASED_HIGHLOW:
                if (!rva_ok(m, rva, 4)) { ERR("%s: reloc out of image", m->name); return -1; }
                *(uint32_t *)rva_ptr(m, rva) += (uint32_t)delta;
                break;
            default:
                ERR("%s: unsupported relocation type %u", m->name, type);
                return -1;
            }
        }
        off += blk->SizeOfBlock;
    }
    return 0;
}

static int bind_imports(wb_module *m)
{
    const pe_data_dir *dir = &nt_of(m)->OptionalHeader.DataDirectory[PE_DIR_IMPORT];
    if (!dir->VirtualAddress || !dir->Size) return 0;

    for (uint32_t off = 0;; off += sizeof(pe_import_descriptor)) {
        if (!rva_ok(m, (uint64_t)dir->VirtualAddress + off, sizeof(pe_import_descriptor))) {
            ERR("%s: import directory overruns image", m->name);
            return -1;
        }
        const pe_import_descriptor *d = rva_ptr(m, dir->VirtualAddress + off);
        if (!d->Name && !d->FirstThunk) break;

        if (!rva_ok(m, d->Name, 1)) { ERR("%s: bad import DLL name", m->name); return -1; }
        const char *dll = rva_ptr(m, d->Name);

        uint32_t lookup_rva = d->OriginalFirstThunk ? d->OriginalFirstThunk : d->FirstThunk;
        for (uint32_t i = 0;; i++) {
            uint64_t lrva = (uint64_t)lookup_rva + i * 8ULL;
            uint64_t irva = (uint64_t)d->FirstThunk + i * 8ULL;
            if (!rva_ok(m, lrva, 8) || !rva_ok(m, irva, 8)) { ERR("%s: bad thunk", m->name); return -1; }

            uint64_t entry = *(uint64_t *)rva_ptr(m, lrva);
            if (!entry) break;

            void *fn;
            char ord_name[32];
            const char *name;
            if (entry & PE_ORDINAL_FLAG64) {
                snprintf(ord_name, sizeof ord_name, "#%u", (unsigned)(entry & 0xFFFF));
                name = ord_name;
                fn = resolve_import(dll, NULL, (uint32_t)(entry & 0xFFFF), 0);
            } else {
                uint64_t hint_rva = entry & 0x7FFFFFFF;
                if (!rva_ok(m, hint_rva, 3)) { ERR("%s: bad hint/name", m->name); return -1; }
                name = (const char *)rva_ptr(m, hint_rva + 2);
                fn = resolve_import(dll, name, 0, 0);
            }

            if (!fn) {
                ERR("%s: unresolved import %s!%s", m->name, dll, name);
                missing_imports++;
                fn = wb_unimplemented_stub();
            }
            *(void **)rva_ptr(m, irva) = fn;
        }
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

static int protect_sections(wb_module *m)
{
    const pe_nt_headers64 *nt = nt_of(m);
    const pe_optional_header64 *oh = &nt->OptionalHeader;
    long ps = sysconf(_SC_PAGESIZE);

    if (oh->SectionAlignment < (uint32_t)ps) {
        /* sections share pages: keep the whole image RWX */
        wb_vm_protect_range(m->base, m->size, PAGE_EXECUTE_READWRITE, NULL);
        return 0;
    }

    const pe_section_header *sec = (const pe_section_header *)
        ((const uint8_t *)&nt->OptionalHeader + nt->FileHeader.SizeOfOptionalHeader);
    uint16_t nsec = nt->FileHeader.NumberOfSections;

    /* copy section info first: the headers page becomes read-only below */
    pe_section_header copy[96];
    if (nsec > 96) { ERR("%s: too many sections", m->name); return -1; }
    memcpy(copy, sec, nsec * sizeof *sec);

    wb_vm_protect_range(m->base, oh->SizeOfHeaders, PAGE_READONLY, NULL);
    for (uint16_t i = 0; i < nsec; i++) {
        uint32_t vsize = copy[i].VirtualSize ? copy[i].VirtualSize : copy[i].SizeOfRawData;
        if (!vsize) continue;
        NTSTATUS st = wb_vm_protect_range(m->base + copy[i].VirtualAddress, vsize,
                                          section_win_prot(copy[i].Characteristics), NULL);
        if (!NT_SUCCESS(st)) { ERR("%s: protect %.8s failed (0x%08x)", m->name, copy[i].Name, (uint32_t)st); return -1; }
    }
    return 0;
}

static wb_module *map_image(const char *path, int is_exe)
{
    uint8_t *file = NULL;
    size_t flen = 0;
    if (read_file(path, &file, &flen) < 0) { ERR("%s: %s", path, strerror(errno)); return NULL; }

    wb_module *m = calloc(1, sizeof *m);
    if (!m) { free(file); return NULL; }
    normalize_name(path, m->name, sizeof m->name);
    snprintf(m->path, sizeof m->path, "%s", path);
    m->is_exe = is_exe;

    /* ---- 1. headers ---- */
    if (flen < sizeof(pe_dos_header)) { ERR("%s: file too small", path); goto fail; }
    const pe_dos_header *dos = (const pe_dos_header *)file;
    if (dos->e_magic != PE_DOS_MAGIC) { ERR("%s: not an MZ executable", path); goto fail; }
    if (dos->e_lfanew < 0 || (uint64_t)dos->e_lfanew + sizeof(pe_nt_headers64) > flen) {
        ERR("%s: bad e_lfanew", path); goto fail;
    }
    const pe_nt_headers64 *nt = (const pe_nt_headers64 *)(file + dos->e_lfanew);
    if (nt->Signature != PE_NT_SIGNATURE) { ERR("%s: missing PE signature", path); goto fail; }
    if (nt->FileHeader.Machine != PE_MACHINE_AMD64) {
        ERR("%s: machine 0x%04x not supported (only x86-64)", path, nt->FileHeader.Machine); goto fail;
    }
    if (nt->OptionalHeader.Magic != PE_OPT_MAGIC_PE32P) { ERR("%s: not PE32+", path); goto fail; }

    const pe_optional_header64 *oh = &nt->OptionalHeader;
    uint64_t sec_off = (uint64_t)dos->e_lfanew + 4 + sizeof(pe_file_header) + nt->FileHeader.SizeOfOptionalHeader;
    uint16_t nsec = nt->FileHeader.NumberOfSections;
    if (sec_off + (uint64_t)nsec * sizeof(pe_section_header) > flen) { ERR("%s: section table out of file", path); goto fail; }
    const pe_section_header *sec = (const pe_section_header *)(file + sec_off);
    if (oh->SizeOfImage == 0 || oh->SizeOfHeaders > oh->SizeOfImage || oh->SizeOfHeaders > flen ||
        sec_off + (uint64_t)nsec * sizeof(pe_section_header) > oh->SizeOfHeaders) {
        ERR("%s: bad SizeOfImage/SizeOfHeaders", path); goto fail;
    }

    /* ---- 2. reserve address space ---- */
    m->pref_base = oh->ImageBase;
    m->size = oh->SizeOfImage;
    m->stack_reserve = oh->SizeOfStackReserve;
    m->nt_offset = (uint32_t)dos->e_lfanew;

    void *want = (void *)(uintptr_t)oh->ImageBase;
    void *p = MAP_FAILED;
    if (!getenv("WB_FORCE_RELOC")) /* test hook: always take the relocation path */
        p = mmap(want, m->size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p == MAP_FAILED || p != want) {
        if (p != MAP_FAILED) munmap(p, m->size);
        p = mmap(NULL, m->size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) { ERR("%s: mmap: %s", path, strerror(errno)); goto fail; }
    }
    m->base = p;

    /* ---- 3. copy headers + sections ---- */
    memcpy(m->base, file, oh->SizeOfHeaders);
    for (uint16_t i = 0; i < nsec; i++) {
        const pe_section_header *s = &sec[i];
        uint32_t vsize = s->VirtualSize ? s->VirtualSize : s->SizeOfRawData;
        if (!rva_ok(m, s->VirtualAddress, vsize)) { ERR("%s: section %.8s outside image", path, s->Name); goto unmap; }
        uint32_t raw = s->SizeOfRawData < vsize ? s->SizeOfRawData : vsize;
        if (raw && !(s->Characteristics & PE_SCN_CNT_UNINIT_DATA)) {
            if ((uint64_t)s->PointerToRawData + raw > flen) { ERR("%s: section %.8s data out of file", path, s->Name); goto unmap; }
            memcpy(m->base + s->VirtualAddress, file + s->PointerToRawData, raw);
        }
    }
    free(file);
    file = NULL;

    /* ---- 4. relocations ---- */
    if (apply_relocations(m) < 0) goto unmap;

    nt = nt_of(m);
    if (nt->OptionalHeader.AddressOfEntryPoint) {
        if (!rva_ok(m, nt->OptionalHeader.AddressOfEntryPoint, 1)) { ERR("%s: bad entry point", path); goto unmap; }
        m->entry = m->base + nt->OptionalHeader.AddressOfEntryPoint;
    } else if (is_exe) {
        ERR("%s: exe without entry point", path); goto unmap;
    }

    wb_vm_register_image(m->base, m->size);

    /* published before binding, so import cycles between DLLs terminate */
    m->next = modules;
    modules = m;

    if (getenv("WB_DEBUG"))
        fprintf(stderr, "winbridge: mapped %s at %p (preferred 0x%llx), %u sections\n",
                m->name, (void *)m->base, (unsigned long long)m->pref_base, nsec);
    return m;

unmap:
    munmap(m->base, m->size);
fail:
    free(file);
    free(m);
    return NULL;
}

static wb_module *finish_load(wb_module *m)
{
    if (bind_imports(m) < 0) return NULL;
    if (protect_sections(m) < 0) return NULL;
    return m;
}

wb_module *wb_load_dll(const char *name)
{
    wb_module *m = wb_find_module(name);
    if (m) return m;
    char norm[64], path[PATH_MAX + 80];
    normalize_name(name, norm, sizeof norm);
    snprintf(path, sizeof path, "%s/%s", builtin_dir(), norm);
    m = map_image(path, 0);
    return m ? finish_load(m) : NULL;
}

wb_module *wb_load_exe(const char *path)
{
    wb_module *m = map_image(path, 1);
    if (!m || !finish_load(m)) return NULL;

    if (missing_imports) {
        ERR("%d import(s) not implemented yet", missing_imports);
        if (!getenv("WB_ALLOW_MISSING")) return NULL;
        ERR("WB_ALLOW_MISSING set: continuing, calls to them will abort");
    }
    return m;
}
