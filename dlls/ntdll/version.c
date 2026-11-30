/* version.c - OS version (RtlGetVersion, RtlVerifyVersionInfo) and the
 * current user's registry path. The version comes from KUSER_SHARED_DATA
 * (Windows 10, build 19045) and is reported to every program, manifested
 * or not (decision D8 in docs/PLANO.md).
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "ntdll.h"
#include "wb/fileinfo.h"
#include "wb/reginfo.h"

#define STATUS_REVISION_MISMATCH ((NTSTATUS)0xC0000059)

typedef struct {
    ULONG   dwOSVersionInfoSize, dwMajorVersion, dwMinorVersion, dwBuildNumber, dwPlatformId;
    WCHAR   szCSDVersion[128];
    USHORT  wServicePackMajor, wServicePackMinor, wSuiteMask;
    uint8_t wProductType, wReserved;
} RTL_OSVERSIONINFOEXW;

#define VER_MINORVERSION     0x01
#define VER_MAJORVERSION     0x02
#define VER_BUILDNUMBER      0x04
#define VER_PLATFORMID       0x08
#define VER_SERVICEPACKMINOR 0x10
#define VER_SERVICEPACKMAJOR 0x20
#define VER_SUITENAME        0x40
#define VER_PRODUCT_TYPE     0x80

static ULONG kusd32(unsigned off) { return *(volatile ULONG *)(uintptr_t)(KUSER_SHARED_DATA_ADDR + off); }

NTSTATUS RtlGetVersion(RTL_OSVERSIONINFOEXW *v)
{
    ULONG size = v->dwOSVersionInfoSize;
    if (size != 276 && size != sizeof *v) return STATUS_INVALID_PARAMETER;
    v->dwMajorVersion = kusd32(KUSD_NT_MAJOR_VERSION);
    v->dwMinorVersion = kusd32(KUSD_NT_MINOR_VERSION);
    v->dwBuildNumber = kusd32(KUSD_NT_BUILD_NUMBER);
    v->dwPlatformId = 2;                              /* VER_PLATFORM_WIN32_NT */
    memset(v->szCSDVersion, 0, sizeof v->szCSDVersion);
    if (size == sizeof *v) {
        v->wServicePackMajor = v->wServicePackMinor = 0;
        v->wSuiteMask = 0x0100;                       /* VER_SUITE_SINGLEUSERTS */
        v->wProductType = 1;                          /* VER_NT_WORKSTATION */
        v->wReserved = 0;
    }
    return STATUS_SUCCESS;
}

uint64_t VerSetConditionMask(uint64_t mask, ULONG type_bit, uint8_t condition)
{
    for (int i = 0; i < 8; i++)
        if (type_bit & (1u << i)) mask |= (uint64_t)(condition & 7) << (i * 3);
    return mask;
}

static int cmp_ok(uint64_t have, uint64_t want, int cond)
{
    switch (cond) {
    case 1: return have == want;                      /* VER_EQUAL */
    case 2: return have > want;                       /* VER_GREATER */
    case 3: return have >= want;                      /* VER_GREATER_EQUAL */
    case 4: return have < want;                       /* VER_LESS */
    case 5: return have <= want;                      /* VER_LESS_EQUAL */
    case 6: return (have & want) == want;             /* VER_AND */
    case 7: return (have & want) != 0;                /* VER_OR */
    default: return 0;
    }
}

static int cond_of(uint64_t mask, ULONG bit)
{
    for (int i = 0; i < 8; i++) if (bit == (1u << i)) return (int)((mask >> (i * 3)) & 7);
    return 0;
}

/* major.minor.spmajor.spminor compare as one number, like Windows */
NTSTATUS RtlVerifyVersionInfo(const RTL_OSVERSIONINFOEXW *want, ULONG type, uint64_t mask)
{
    if (!type || !mask) return STATUS_INVALID_PARAMETER;
    RTL_OSVERSIONINFOEXW have;
    have.dwOSVersionInfoSize = sizeof have;
    RtlGetVersion(&have);

    ULONG vparts = type & (VER_MAJORVERSION | VER_MINORVERSION | VER_SERVICEPACKMAJOR | VER_SERVICEPACKMINOR);
    if (vparts) {
        int cond = 0;
        static const ULONG order[4] = { VER_MAJORVERSION, VER_MINORVERSION, VER_SERVICEPACKMAJOR, VER_SERVICEPACKMINOR };
        for (int i = 0; i < 4 && !cond; i++) if (vparts & order[i]) cond = cond_of(mask, order[i]);
        uint64_t h = 0, w = 0;
        if (vparts & VER_MAJORVERSION)     { h |= (uint64_t)have.dwMajorVersion << 48;    w |= (uint64_t)want->dwMajorVersion << 48; }
        if (vparts & VER_MINORVERSION)     { h |= (uint64_t)have.dwMinorVersion << 32;    w |= (uint64_t)want->dwMinorVersion << 32; }
        if (vparts & VER_SERVICEPACKMAJOR) { h |= (uint64_t)have.wServicePackMajor << 16; w |= (uint64_t)want->wServicePackMajor << 16; }
        if (vparts & VER_SERVICEPACKMINOR) { h |= have.wServicePackMinor;                 w |= want->wServicePackMinor; }
        if (!cmp_ok(h, w, cond)) return STATUS_REVISION_MISMATCH;
    }
    if ((type & VER_BUILDNUMBER) && !cmp_ok(have.dwBuildNumber, want->dwBuildNumber, cond_of(mask, VER_BUILDNUMBER)))
        return STATUS_REVISION_MISMATCH;
    if ((type & VER_PLATFORMID) && !cmp_ok(have.dwPlatformId, want->dwPlatformId, cond_of(mask, VER_PLATFORMID)))
        return STATUS_REVISION_MISMATCH;
    if ((type & VER_PRODUCT_TYPE) && !cmp_ok(have.wProductType, want->wProductType, cond_of(mask, VER_PRODUCT_TYPE)))
        return STATUS_REVISION_MISMATCH;
    if ((type & VER_SUITENAME) && !cmp_ok(have.wSuiteMask, want->wSuiteMask, cond_of(mask, VER_SUITENAME)))
        return STATUS_REVISION_MISMATCH;
    return STATUS_SUCCESS;
}

/* ---- current user ---- */

NTSTATUS RtlFormatCurrentUserKeyPath(PUNICODE_STRING path)
{
    static const char src[] = WB_USER_KEY_PATH;
    size_t n = sizeof src - 1;
    path->Buffer = RtlAllocateHeap(nt_process_heap(), 0, (n + 1) * 2);
    if (!path->Buffer) return STATUS_NO_MEMORY;
    for (size_t i = 0; i <= n; i++) path->Buffer[i] = (WCHAR)src[i];
    path->Length = (USHORT)(n * 2);
    path->MaximumLength = (USHORT)(n * 2 + 2);
    return STATUS_SUCCESS;
}

NTSTATUS RtlOpenCurrentUser(ACCESS_MASK access, PHANDLE key)
{
    UNICODE_STRING us;
    NTSTATUS st = RtlFormatCurrentUserKeyPath(&us);
    if (!NT_SUCCESS(st)) return st;
    OBJECT_ATTRIBUTES oa = { sizeof oa, NULL, &us, OBJ_CASE_INSENSITIVE, NULL, NULL };
    st = NtOpenKey(key, access, &oa);
    RtlFreeUnicodeString(&us);
    return st;
}
