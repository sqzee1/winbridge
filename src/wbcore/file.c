/* file.c - File objects and synchronous read/write.
 * Phase 2 covers fd-backed handles (std streams). Opening files by path
 * (NtCreateFile, drive letters, case folding) is phase 5.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define _GNU_SOURCE
#include "wbcore.h"

#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

NTSTATUS wb_errno_to_status(int err)
{
    switch (err) {
    case ENOENT:  return STATUS_OBJECT_NAME_NOT_FOUND;
    case ENOTDIR: return STATUS_OBJECT_PATH_NOT_FOUND;
    case EACCES:
    case EPERM:   return STATUS_ACCESS_DENIED;
    case ENAMETOOLONG: return STATUS_OBJECT_NAME_INVALID;
    case EBADF:   return STATUS_INVALID_HANDLE;
    case EFAULT:  return STATUS_ACCESS_VIOLATION;
    case EINVAL:  return STATUS_INVALID_PARAMETER;
    case ENOMEM:  return STATUS_NO_MEMORY;
    case EPIPE:   return STATUS_PIPE_BROKEN;
    case ENOSPC:  return STATUS_DISK_FULL;
    default:      return STATUS_UNSUCCESSFUL;
    }
}

NTSTATUS wb_file_from_fd(int fd, int owns_fd, HANDLE *out)
{
    wb_object *o = wb_obj_new(WB_OBJ_FILE);
    if (!o) return STATUS_NO_MEMORY;
    o->u.file.fd = fd;
    o->u.file.owns_fd = owns_fd;
    NTSTATUS st = wb_handle_alloc(o, out);
    wb_obj_release(o);
    return st;
}

/* Open an existing file. Phase 3 needs this for the DLL loader; creating,
 * overwriting, share modes and directories come with phase 5. */
static NTSTATUS open_existing(PHANDLE out, ACCESS_MASK access, POBJECT_ATTRIBUTES oa, PIO_STATUS_BLOCK iosb)
{
    if (!out || !iosb) return STATUS_ACCESS_VIOLATION;
    char path[4096];
    NTSTATUS st = wb_nt_path_to_unix(oa, path, sizeof path);
    if (!NT_SUCCESS(st)) return st;

    int wants_write = (access & (GENERIC_WRITE | FILE_WRITE_DATA | FILE_APPEND_DATA)) != 0;
    int fd = open(path, (wants_write ? O_RDWR : O_RDONLY) | O_CLOEXEC);
    if (fd < 0) return wb_errno_to_status(errno);

    HANDLE h;
    st = wb_file_from_fd(fd, 1, &h);
    if (!NT_SUCCESS(st)) { close(fd); return st; }
    *out = h;
    iosb->u.Status = STATUS_SUCCESS;
    iosb->Information = FILE_OPENED;
    return STATUS_SUCCESS;
}

NTSTATUS wb_NtOpenFile(PHANDLE FileHandle, ACCESS_MASK DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes,
                       PIO_STATUS_BLOCK IoStatusBlock, ULONG ShareAccess, ULONG OpenOptions)
{
    (void)ShareAccess; (void)OpenOptions;
    return open_existing(FileHandle, DesiredAccess, ObjectAttributes, IoStatusBlock);
}

NTSTATUS wb_NtCreateFile(PHANDLE FileHandle, ACCESS_MASK DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes,
                         PIO_STATUS_BLOCK IoStatusBlock, PLARGE_INTEGER AllocationSize, ULONG FileAttributes,
                         ULONG ShareAccess, ULONG CreateDisposition, ULONG CreateOptions, PVOID EaBuffer, ULONG EaLength)
{
    (void)AllocationSize; (void)FileAttributes; (void)ShareAccess; (void)CreateOptions; (void)EaBuffer; (void)EaLength;
    if (CreateDisposition != FILE_OPEN) return STATUS_NOT_IMPLEMENTED; /* create/overwrite: phase 5 */
    return open_existing(FileHandle, DesiredAccess, ObjectAttributes, IoStatusBlock);
}

/* explicit offset unless absent or one of the "current position" markers (negative) */
static int use_offset(const LARGE_INTEGER *off)
{
    return off && off->QuadPart >= 0;
}

typedef ssize_t (*io_fn)(int, void *, size_t, off_t, int);

static ssize_t do_read(int fd, void *b, size_t n, off_t off, int pos)  { return pos ? pread(fd, b, n, off) : read(fd, b, n); }
static ssize_t do_write(int fd, void *b, size_t n, off_t off, int pos) { return pos ? pwrite(fd, b, n, off) : write(fd, b, n); }

static NTSTATUS file_io(HANDLE h, HANDLE event, PVOID apc, PIO_STATUS_BLOCK iosb,
                        PVOID buf, ULONG len, PLARGE_INTEGER off, int is_write)
{
    if (!iosb) return STATUS_ACCESS_VIOLATION;
    if (apc) return STATUS_NOT_IMPLEMENTED;   /* APC completion: later */

    NTSTATUS st;
    wb_object *o = wb_handle_ref(h, WB_OBJ_FILE, &st);
    if (!o) return st;

    io_fn fn = is_write ? do_write : do_read;
    int pos = use_offset(off);
    off_t offset = pos ? (off_t)off->QuadPart : 0;
    size_t done = 0;
    st = STATUS_SUCCESS;

    while (done < len) {
        ssize_t n = fn(o->u.file.fd, (char *)buf + done, len - done, offset + (off_t)done, pos);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (pos && errno == ESPIPE) { pos = 0; continue; }  /* pipe/tty: offset meaningless */
            st = wb_errno_to_status(errno);
            break;
        }
        if (n == 0) {                     /* EOF on read */
            if (!done) st = STATUS_END_OF_FILE;
            break;
        }
        done += (size_t)n;
        if (!is_write) break;             /* reads return what is available, like Windows */
    }
    wb_obj_release(o);

    iosb->u.Status = st;
    iosb->Information = done;

    /* synchronous completion still signals the optional event */
    if (event && NT_SUCCESS(st)) wb_NtSetEvent(event, NULL);
    return st;
}

NTSTATUS wb_NtWriteFile(HANDLE FileHandle, HANDLE Event, PVOID ApcRoutine, PVOID ApcContext,
                        PIO_STATUS_BLOCK IoStatusBlock, PVOID Buffer, ULONG Length,
                        PLARGE_INTEGER ByteOffset, PULONG Key)
{
    (void)ApcContext; (void)Key;
    return file_io(FileHandle, Event, ApcRoutine, IoStatusBlock, Buffer, Length, ByteOffset, 1);
}

NTSTATUS wb_NtReadFile(HANDLE FileHandle, HANDLE Event, PVOID ApcRoutine, PVOID ApcContext,
                       PIO_STATUS_BLOCK IoStatusBlock, PVOID Buffer, ULONG Length,
                       PLARGE_INTEGER ByteOffset, PULONG Key)
{
    (void)ApcContext; (void)Key;
    return file_io(FileHandle, Event, ApcRoutine, IoStatusBlock, Buffer, Length, ByteOffset, 0);
}
