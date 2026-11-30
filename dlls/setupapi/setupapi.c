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
