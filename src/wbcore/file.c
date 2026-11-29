/* file.c - File objects and synchronous read/write.
 * Phase 2 covers fd-backed handles (std streams). Opening files by path
 * (NtCreateFile, drive letters, case folding) is phase 5.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define _GNU_SOURCE
#include "wbcore.h"

#include <errno.h>
#include <unistd.h>

NTSTATUS wb_errno_to_status(int err)
{
    switch (err) {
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
