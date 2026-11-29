/* section.c - section objects and views.
 * Phase 3: image sections (SEC_IMAGE) only, which is what the DLL loader
 * needs. File-backed data sections and pagefile sections (shared memory)
 * come later.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "wbcore.h"
#include "loader/image.h"

NTSTATUS wb_NtCreateSection(PHANDLE SectionHandle, ACCESS_MASK DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes,
                            PLARGE_INTEGER MaximumSize, ULONG SectionPageProtection, ULONG AllocationAttributes,
                            HANDLE FileHandle)
{
    (void)DesiredAccess; (void)MaximumSize; (void)SectionPageProtection;
    if (!SectionHandle) return STATUS_ACCESS_VIOLATION;
    if (ObjectAttributes && ObjectAttributes->ObjectName && ObjectAttributes->ObjectName->Length)
        return STATUS_NOT_IMPLEMENTED;                 /* named sections: wbserver */
    if (!(AllocationAttributes & SEC_IMAGE) || !FileHandle)
        return STATUS_NOT_IMPLEMENTED;                 /* data/pagefile sections: later */

    NTSTATUS st;
    wb_object *file = wb_handle_ref(FileHandle, WB_OBJ_FILE, &st);
    if (!file) return st;

    st = wb_image_validate(file->u.file.fd);
    if (!NT_SUCCESS(st)) { wb_obj_release(file); return st; }

    wb_object *sec = wb_obj_new(WB_OBJ_SECTION);
    if (!sec) { wb_obj_release(file); return STATUS_NO_MEMORY; }
    sec->u.section.file = file;                        /* section keeps the file alive */

    HANDLE h;
    st = wb_handle_alloc(sec, &h);
    wb_obj_release(sec);
    if (NT_SUCCESS(st)) *SectionHandle = h;
    return st;
}

NTSTATUS wb_NtMapViewOfSection(HANDLE SectionHandle, HANDLE ProcessHandle, PPVOID BaseAddress, ULONG_PTR ZeroBits,
                               SIZE_T CommitSize, PLARGE_INTEGER SectionOffset, PSIZE_T ViewSize,
                               ULONG InheritDisposition, ULONG AllocationType, ULONG Win32Protect)
{
    (void)ZeroBits; (void)CommitSize; (void)SectionOffset; (void)InheritDisposition;
    (void)AllocationType; (void)Win32Protect;
    if (ProcessHandle != NtCurrentProcess()) return STATUS_NOT_IMPLEMENTED;
    if (!BaseAddress || !ViewSize) return STATUS_ACCESS_VIOLATION;
    if (*BaseAddress) return STATUS_NOT_IMPLEMENTED;   /* caller-chosen address: later */

    NTSTATUS st;
    wb_object *sec = wb_handle_ref(SectionHandle, WB_OBJ_SECTION, &st);
    if (!sec) return st;

    void *base;
    size_t size;
    st = wb_image_map(sec->u.section.file->u.file.fd, 0, &base, &size);
    wb_obj_release(sec);
    if (!NT_SUCCESS(st)) return st;

    *BaseAddress = base;
    *ViewSize = size;
    return st;   /* STATUS_SUCCESS or STATUS_IMAGE_NOT_AT_BASE: ntdll relocates */
}

NTSTATUS wb_NtUnmapViewOfSection(HANDLE ProcessHandle, PVOID BaseAddress)
{
    if (ProcessHandle != NtCurrentProcess()) return STATUS_NOT_IMPLEMENTED;
    return wb_vm_unmap_image(BaseAddress);
}
