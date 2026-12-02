/* cfgmgr32.c - Configuration Manager with an empty device tree (phase
 * 10). The Khronos Vulkan loader and Chromium's device code walk display
 * adapters through it; with no devnodes they fall back to the registry
 * and the default search paths.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "wb/minidll.h"

typedef DWORD CONFIGRET, DEVINST;

#define CR_SUCCESS          0x00
#define CR_INVALID_POINTER  0x03
#define CR_NO_SUCH_DEVNODE  0x0D
#define CR_NO_SUCH_VALUE    0x25
#define CR_BUFFER_SMALL     0x1A

CONFIGRET CM_Locate_DevNodeW(DEVINST *dn, const WCHAR *id, ULONG flags)
{
    (void)id; (void)flags;
    if (!dn) return CR_INVALID_POINTER;
    *dn = 0;
    return CR_NO_SUCH_DEVNODE;
}

CONFIGRET CM_Get_Child(DEVINST *child, DEVINST dn, ULONG flags)
{
    (void)dn; (void)flags;
    if (!child) return CR_INVALID_POINTER;
    *child = 0;
    return CR_NO_SUCH_DEVNODE;
}

CONFIGRET CM_Get_Sibling(DEVINST *sib, DEVINST dn, ULONG flags)
{
    (void)dn; (void)flags;
    if (!sib) return CR_INVALID_POINTER;
    *sib = 0;
    return CR_NO_SUCH_DEVNODE;
}

CONFIGRET CM_Get_DevNode_Status(ULONG *status, ULONG *problem, DEVINST dn, ULONG flags)
{
    (void)dn; (void)flags;
    if (status) *status = 0;
    if (problem) *problem = 0;
    return CR_NO_SUCH_DEVNODE;
}

CONFIGRET CM_Get_Device_IDW(DEVINST dn, WCHAR *buf, ULONG len, ULONG flags)
{
    (void)dn; (void)flags;
    if (buf && len) buf[0] = 0;
    return CR_NO_SUCH_DEVNODE;
}

/* the list is empty: one terminating NUL */
CONFIGRET CM_Get_Device_ID_List_SizeW(ULONG *len, const WCHAR *filter, ULONG flags)
{
    (void)filter; (void)flags;
    if (!len) return CR_INVALID_POINTER;
    *len = 1;
    return CR_SUCCESS;
}

CONFIGRET CM_Get_Device_ID_ListW(const WCHAR *filter, WCHAR *buf, ULONG len, ULONG flags)
{
    (void)filter; (void)flags;
    if (!buf) return CR_INVALID_POINTER;
    if (len < 1) return CR_BUFFER_SMALL;
    buf[0] = 0;
    return CR_SUCCESS;
}

CONFIGRET CM_Get_DevNode_Registry_PropertyW(DEVINST dn, ULONG prop, ULONG *type, void *buf, ULONG *len, ULONG flags)
{
    (void)dn; (void)prop; (void)buf; (void)flags;
    if (type) *type = 0;
    if (len) *len = 0;
    return CR_NO_SUCH_DEVNODE;
}

CONFIGRET CM_Open_DevNode_Key(DEVINST dn, DWORD access, ULONG profile, DWORD disp, HANDLE *key, ULONG flags)
{
    (void)dn; (void)access; (void)profile; (void)disp; (void)flags;
    if (key) *key = (HANDLE)(LONG_PTR)-1;
    return CR_NO_SUCH_DEVNODE;
}
