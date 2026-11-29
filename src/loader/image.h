/* image.h - kernel-side PE image mapping (what NtMapViewOfSection does).
 * Imports, DLL loading and initialization are ntdll's job (dlls/ntdll/ldr.c).
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef WB_IMAGE_H
#define WB_IMAGE_H

#include "wb/nttypes.h"
#include <stddef.h>

/* Validate PE32+ x86-64 headers of an open file. */
NTSTATUS wb_image_validate(int fd);

/* Map an image: reserve SizeOfImage (at ImageBase if free), copy headers
 * and sections, register with the memory manager, apply section
 * protections. Relocations are applied only if relocate_now is set
 * (bootstrap of ntdll); otherwise ntdll does them, like on Windows.
 * Returns STATUS_SUCCESS, STATUS_IMAGE_NOT_AT_BASE, or an error. */
NTSTATUS wb_image_map(int fd, int relocate_now, void **base, size_t *size);

/* Export by name, no forwarders. Boot use only (gate pointer, entry thunks). */
void *wb_image_export(void *base, const char *name);

#endif
