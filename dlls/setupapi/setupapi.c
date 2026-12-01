/* setupapi.c - the device-installation API, as much as DXVK asks (phase 8b):
 * it lists monitor device interfaces to read their EDID from the registry.
 * There are no devices to list: a device information set is always empty.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "wb/minidll.h"

#define ERROR_NO_MORE_ITEMS    259
#define ERROR_INVALID_HANDLE_SA 6
#define EMPTY_SET ((HANDLE)(ULONG_PTR)0x5E7)   /* the one (empty) set */
#define INVALID_HANDLE ((HANDLE)(LONG_PTR)-1)

EXPORT HANDLE SetupDiGetClassDevsW(const void *guid, LPCWSTR enumerator, HWND parent, DWORD flags)
{
    (void)guid; (void)enumerator; (void)parent; (void)flags;
    return EMPTY_SET;
}

EXPORT HANDLE SetupDiGetClassDevsA(const void *guid, LPCSTR enumerator, HWND parent, DWORD flags)
{
    (void)guid; (void)enumerator; (void)parent; (void)flags;
    return EMPTY_SET;
}

EXPORT BOOL SetupDiDestroyDeviceInfoList(HANDLE set)
{
    if (set != EMPTY_SET) { SetLastError(ERROR_INVALID_HANDLE_SA); return FALSE; }
    return TRUE;
}

EXPORT BOOL SetupDiEnumDeviceInterfaces(HANDLE set, void *dev, const void *guid, DWORD index, void *data)
{
    (void)dev; (void)guid; (void)index; (void)data;
    SetLastError(set == EMPTY_SET ? ERROR_NO_MORE_ITEMS : ERROR_INVALID_HANDLE_SA);
    return FALSE;
}

EXPORT BOOL SetupDiEnumDeviceInfo(HANDLE set, DWORD index, void *data)
{
    (void)index; (void)data;
    SetLastError(set == EMPTY_SET ? ERROR_NO_MORE_ITEMS : ERROR_INVALID_HANDLE_SA);
    return FALSE;
}

EXPORT BOOL SetupDiGetDeviceInterfaceDetailW(HANDLE set, void *iface, void *detail, DWORD size, DWORD *needed, void *dev)
{
    (void)iface; (void)detail; (void)size; (void)needed; (void)dev;
    SetLastError(set == EMPTY_SET ? ERROR_NO_MORE_ITEMS : ERROR_INVALID_HANDLE_SA);
    return FALSE;
}

EXPORT HANDLE SetupDiOpenDevRegKey(HANDLE set, void *dev, DWORD scope, DWORD profile, DWORD type, DWORD access)
{
    (void)dev; (void)scope; (void)profile; (void)type; (void)access;
    SetLastError(set == EMPTY_SET ? ERROR_NO_MORE_ITEMS : ERROR_INVALID_HANDLE_SA);
    return INVALID_HANDLE;
}

/* ---------------- configuration manager ----------------
 * One device node, the root. Programs walk up from a device to find its
 * parent; with no devices enumerated they stop at the root. */

#define CR_SUCCESS          0x00
#define CR_INVALID_POINTER  0x03
#define CR_INVALID_DEVNODE  0x05
#define CR_NO_SUCH_DEVNODE  0x0D
#define CR_BUFFER_SMALL     0x1A
#define ROOT_DEVNODE        1

EXPORT DWORD CM_Locate_DevNodeA(DWORD *node, LPCSTR id, ULONG flags)
{
    (void)flags;
    if (!node) return CR_INVALID_POINTER;
    *node = 0;
    if (id && id[0] && !(id[0] == 'H' && id[1] == 'T' && id[2] == 'R' && id[3] == 'E' && id[4] == 'E')) return CR_NO_SUCH_DEVNODE;
    *node = ROOT_DEVNODE;
    return CR_SUCCESS;
}

EXPORT DWORD CM_Locate_DevNodeW(DWORD *node, LPCWSTR id, ULONG flags)
{
    (void)flags;
    if (!node) return CR_INVALID_POINTER;
    *node = 0;
    if (id && id[0] && !(id[0] == 'H' && id[1] == 'T' && id[2] == 'R' && id[3] == 'E' && id[4] == 'E')) return CR_NO_SUCH_DEVNODE;
    *node = ROOT_DEVNODE;
    return CR_SUCCESS;
}

EXPORT DWORD CM_Get_Parent(DWORD *parent, DWORD node, ULONG flags)
{
    (void)flags;
    if (!parent) return CR_INVALID_POINTER;
    *parent = 0;
    return node == ROOT_DEVNODE ? CR_NO_SUCH_DEVNODE : CR_INVALID_DEVNODE;
}

static const char root[] = "HTREE\\ROOT\\0";

EXPORT DWORD CM_Get_Device_IDA(DWORD node, LPSTR buf, ULONG len, ULONG flags)
{
    (void)flags;
    if (!buf) return CR_INVALID_POINTER;
    if (node != ROOT_DEVNODE) return CR_INVALID_DEVNODE;
    if (len < sizeof root - 1) return CR_BUFFER_SMALL;
    for (ULONG i = 0; i < sizeof root && i < len; i++) buf[i] = root[i];
    return CR_SUCCESS;
}

EXPORT DWORD CM_Get_Device_IDW(DWORD node, LPWSTR buf, ULONG len, ULONG flags)
{
    (void)flags;
    if (!buf) return CR_INVALID_POINTER;
    if (node != ROOT_DEVNODE) return CR_INVALID_DEVNODE;
    if (len < sizeof root - 1) return CR_BUFFER_SMALL;
    for (ULONG i = 0; i < sizeof root && i < len; i++) buf[i] = (WCHAR)root[i];
    return CR_SUCCESS;
}
