/* section.c - section objects and views.
 *
 *   SEC_IMAGE        a PE file; views are mapped by the image loader
 *   pagefile-backed  (no file) memory in a memfd: shared memory
 *   file-backed      the file's own fd: views are mmap(MAP_SHARED) of it
 *
 * A named section lives in the wbserver, which keeps its fd and hands a
 * copy to every process that opens it (SCM_RIGHTS), so all views of it in
 * every process are the same pages.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define _GNU_SOURCE
#include "wbcore.h"
#include "server.h"
#include "loader/image.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define STATUS_INVALID_PARAMETER_4 ((NTSTATUS)0xC00000F2)

static int prot_writable(ULONG p)
{
    p &= 0xFF;
    return p == PAGE_READWRITE || p == PAGE_EXECUTE_READWRITE;
}

static int prot_valid(ULONG p)
{
    switch (p & 0xFF) {
    case PAGE_READONLY: case PAGE_READWRITE: case PAGE_WRITECOPY:
    case PAGE_EXECUTE_READ: case PAGE_EXECUTE_READWRITE: case PAGE_EXECUTE_WRITECOPY:
        return 1;
    default:
        return 0;
    }
}

static NTSTATUS publish(wb_object *sec, PHANDLE out)
{
    HANDLE h;
    NTSTATUS st = wb_handle_alloc(sec, &h);
    wb_obj_release(sec);
    if (NT_SUCCESS(st)) *out = h;
    return st;
}

static NTSTATUS create_image(PHANDLE out, HANDLE FileHandle)
{
    NTSTATUS st;
    wb_object *file = wb_handle_ref(FileHandle, WB_OBJ_FILE, &st);
    if (!file) return st;

    st = wb_image_validate(file->u.file.fd);
    if (!NT_SUCCESS(st)) { wb_obj_release(file); return st; }

    wb_object *sec = wb_obj_new(WB_OBJ_SECTION);
    if (!sec) { wb_obj_release(file); return STATUS_NO_MEMORY; }
    sec->u.section.file = file;                        /* section keeps the file alive */
    sec->u.section.fd = -1;
    return publish(sec, out);
}

/* memory of a new data section: memfd or a dup of the file's fd */
static NTSTATUS data_fd(HANDLE FileHandle, int64_t max, ULONG prot, int *fd_out, int64_t *size_out)
{
    if (!FileHandle) {
        if (max <= 0) return STATUS_INVALID_PARAMETER_4;
        int fd = memfd_create("wbsection", MFD_CLOEXEC);
        if (fd < 0) return wb_errno_to_status(errno);
        if (ftruncate(fd, (off_t)max) < 0) { close(fd); return STATUS_SECTION_TOO_BIG; }
        *fd_out = fd;
        *size_out = max;
        return STATUS_SUCCESS;
    }

    NTSTATUS st;
    wb_object *file = wb_handle_ref(FileHandle, WB_OBJ_FILE, &st);
    if (!file) return st;
    int ffd = file->u.file.fd;
    int mode = fcntl(ffd, F_GETFL) & O_ACCMODE;
    struct stat sb;
    if (file->u.file.is_dir || file->u.file.is_pipe || fstat(ffd, &sb) < 0) { wb_obj_release(file); return STATUS_INVALID_PARAMETER; }
    /* a writable mapping needs a file opened for writing */
    if (prot_writable(prot) && mode != O_RDWR) { wb_obj_release(file); return STATUS_ACCESS_DENIED; }

    int64_t size = max ? max : (int64_t)sb.st_size;
    if (size == 0) { wb_obj_release(file); return STATUS_MAPPED_FILE_SIZE_ZERO; }
    if (size > sb.st_size) {
        /* Windows grows the file to the section size when it can write */
        if (!prot_writable(prot) || ftruncate(ffd, (off_t)size) < 0) { wb_obj_release(file); return STATUS_SECTION_TOO_BIG; }
    }
    int fd = fcntl(ffd, F_DUPFD_CLOEXEC, 3);
    wb_obj_release(file);
    if (fd < 0) return wb_errno_to_status(errno);
    *fd_out = fd;
    *size_out = size;
    return STATUS_SUCCESS;
}

NTSTATUS wb_NtCreateSection(PHANDLE SectionHandle, ACCESS_MASK DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes,
                            PLARGE_INTEGER MaximumSize, ULONG SectionPageProtection, ULONG AllocationAttributes,
                            HANDLE FileHandle)
{
    (void)DesiredAccess;
    if (!SectionHandle) return STATUS_ACCESS_VIOLATION;
    int is_named = ObjectAttributes && ObjectAttributes->ObjectName && ObjectAttributes->ObjectName->Length;

    if (AllocationAttributes & SEC_IMAGE) {
        if (!FileHandle) return STATUS_INVALID_PARAMETER;
        if (is_named) return STATUS_NOT_IMPLEMENTED;      /* named image sections: nobody needs them yet */
        return create_image(SectionHandle, FileHandle);
    }
    if (!prot_valid(SectionPageProtection)) return STATUS_INVALID_PAGE_PROTECTION;

    int fd = -1;
    int64_t size = 0;
    NTSTATUS st = data_fd(FileHandle, MaximumSize ? MaximumSize->QuadPart : 0, SectionPageProtection, &fd, &size);
    if (!NT_SUCCESS(st)) return st;

    wb_object *sec = wb_obj_new(WB_OBJ_SECTION);
    if (!sec) { close(fd); return STATUS_NO_MEMORY; }
    sec->u.section.fd = fd;
    sec->u.section.size = size;
    sec->u.section.prot = SectionPageProtection & 0xFF;

    NTSTATUS ret = STATUS_SUCCESS;
    if (is_named) {
        wbs_req rq;
        wbs_rsp rs;
        memset(&rq, 0, sizeof rq);
        rq.op = WBS_CREATE;
        rq.type = WBS_SECTION;
        rq.a = size;
        rq.b = sec->u.section.prot;
        if (ObjectAttributes->Attributes & OBJ_OPENIF) rq.flags |= WBS_F_OPEN_IF;
        st = wbs_name_from_oa(ObjectAttributes, rq.name, &rq.name_len);
        int got = -1;
        if (NT_SUCCESS(st)) st = wbs_call(&rq, fd, &rs, &got);
        if (!NT_SUCCESS(st)) { wb_obj_release(sec); return st; }
        if (got >= 0) {
            /* an existing section: use its memory, not ours */
            close(sec->u.section.fd);
            sec->u.section.fd = got;
            sec->u.section.size = rs.value;
            sec->u.section.prot = (ULONG)rs.value2;
        }
        sec->sid = rs.id;
        ret = st;                                          /* STATUS_OBJECT_NAME_EXISTS too */
    }
    st = wb_handle_apply_oa(publish(sec, SectionHandle), SectionHandle, ObjectAttributes);
    return NT_SUCCESS(st) ? ret : st;
}

NTSTATUS wb_NtOpenSection(PHANDLE SectionHandle, ACCESS_MASK DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes)
{
    (void)DesiredAccess;
    if (!SectionHandle) return STATUS_ACCESS_VIOLATION;
    if (!ObjectAttributes || !ObjectAttributes->ObjectName || !ObjectAttributes->ObjectName->Length)
        return STATUS_OBJECT_NAME_INVALID;

    wbs_req rq;
    wbs_rsp rs;
    memset(&rq, 0, sizeof rq);
    rq.op = WBS_OPEN;
    rq.type = WBS_SECTION;
    NTSTATUS st = wbs_name_from_oa(ObjectAttributes, rq.name, &rq.name_len);
    int fd = -1;
    if (NT_SUCCESS(st)) st = wbs_call(&rq, -1, &rs, &fd);
    if (!NT_SUCCESS(st)) return st;

    wb_object *sec = wb_obj_new(WB_OBJ_SECTION);
    if (!sec) { if (fd >= 0) close(fd); wbs_close(rs.id); return STATUS_NO_MEMORY; }
    sec->sid = rs.id;
    sec->u.section.fd = fd;
    sec->u.section.size = rs.value;
    sec->u.section.prot = (ULONG)rs.value2;
    return publish(sec, SectionHandle);
}

NTSTATUS wb_NtMapViewOfSection(HANDLE SectionHandle, HANDLE ProcessHandle, PPVOID BaseAddress, ULONG_PTR ZeroBits,
                               SIZE_T CommitSize, PLARGE_INTEGER SectionOffset, PSIZE_T ViewSize,
                               ULONG InheritDisposition, ULONG AllocationType, ULONG Win32Protect)
{
    (void)ZeroBits; (void)CommitSize; (void)InheritDisposition; (void)AllocationType;
    if (ProcessHandle != NtCurrentProcess()) return STATUS_NOT_IMPLEMENTED;
    if (!BaseAddress || !ViewSize) return STATUS_ACCESS_VIOLATION;

    NTSTATUS st;
    wb_object *sec = wb_handle_ref(SectionHandle, WB_OBJ_SECTION, &st);
    if (!sec) return st;

    if (sec->u.section.file) {
        void *base;
        size_t size;
        if (*BaseAddress) { wb_obj_release(sec); return STATUS_NOT_IMPLEMENTED; }   /* caller-chosen address: later */
        st = wb_image_map(sec->u.section.file->u.file.fd, 0, &base, &size);
        wb_obj_release(sec);
        if (!NT_SUCCESS(st)) return st;
        *BaseAddress = base;
        *ViewSize = size;
        return st;   /* STATUS_SUCCESS or STATUS_IMAGE_NOT_AT_BASE: ntdll relocates */
    }

    int64_t off = SectionOffset ? SectionOffset->QuadPart : 0;
    int64_t size = sec->u.section.size;
    ULONG max = sec->u.section.prot;
    if (off < 0 || (off & 0xFFFF)) { wb_obj_release(sec); return STATUS_MAPPED_ALIGNMENT; }
    if (off >= size) { wb_obj_release(sec); return STATUS_INVALID_VIEW_SIZE; }
    int64_t len = *ViewSize ? (int64_t)*ViewSize : size - off;
    if (len <= 0 || off + len > size) { wb_obj_release(sec); return STATUS_INVALID_VIEW_SIZE; }
    if (!prot_valid(Win32Protect)) { wb_obj_release(sec); return STATUS_INVALID_PAGE_PROTECTION; }
    /* a read-write view of a read-only section is refused; copy-on-write is fine */
    if (prot_writable(Win32Protect) && !prot_writable(max)) { wb_obj_release(sec); return STATUS_ACCESS_DENIED; }

    void *base = *BaseAddress;
    st = wb_vm_map_view(sec->u.section.fd, (uint64_t)off, (size_t)len, Win32Protect, &base);
    wb_obj_release(sec);
    if (!NT_SUCCESS(st)) return st;
    *BaseAddress = base;
    *ViewSize = ((size_t)len + 0xFFF) & ~(size_t)0xFFF;
    return STATUS_SUCCESS;
}

NTSTATUS wb_NtUnmapViewOfSection(HANDLE ProcessHandle, PVOID BaseAddress)
{
    if (ProcessHandle != NtCurrentProcess()) return STATUS_NOT_IMPLEMENTED;
    return wb_vm_unmap_view(BaseAddress);
}

#define STATUS_SECTION_NOT_IMAGE  ((NTSTATUS)0xC0000049)
#define STATUS_INVALID_INFO_CLASS ((NTSTATUS)0xC0000003)

NTSTATUS wb_NtQuerySection(HANDLE SectionHandle, ULONG SectionInformationClass, PVOID SectionInformation,
                           SIZE_T SectionInformationLength, PSIZE_T ResultLength)
{
    if (!SectionInformation) return STATUS_ACCESS_VIOLATION;
    NTSTATUS st;
    wb_object *sec = wb_handle_ref(SectionHandle, WB_OBJ_SECTION, &st);
    if (!sec) return st;
    int image = sec->u.section.file != NULL && sec->u.section.fd < 0;
    SIZE_T need;
    switch (SectionInformationClass) {
    case 0: {                                       /* SectionBasicInformation */
        need = 24;
        if (SectionInformationLength < need) { st = STATUS_INFO_LENGTH_MISMATCH; break; }
        uint8_t *p = SectionInformation;
        memset(p, 0, need);
        *(ULONG *)(p + 8) = image ? 0x01800000u : 0x08000000u;   /* SEC_IMAGE|SEC_FILE or SEC_COMMIT */
        *(int64_t *)(p + 16) = image ? (int64_t)lseek(sec->u.section.file->u.file.fd, 0, SEEK_END)
                                     : sec->u.section.size;
        st = STATUS_SUCCESS;
        break;
    }
    case 1:                                         /* SectionImageInformation */
        need = 64;
        if (!image) { st = STATUS_SECTION_NOT_IMAGE; break; }
        if (SectionInformationLength < need) { st = STATUS_INFO_LENGTH_MISMATCH; break; }
        memset(SectionInformation, 0, need);
        st = STATUS_SUCCESS;
        break;
    default:
        need = 0;
        st = STATUS_INVALID_INFO_CLASS;
        break;
    }
    wb_obj_release(sec);
    if (ResultLength && NT_SUCCESS(st)) *ResultLength = need;
    return st;
}
