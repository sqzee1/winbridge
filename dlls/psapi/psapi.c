/* psapi.c - psapi.dll. Since Windows 7 its functions live in kernel32 as
 * K32*; psapi.dll only forwards to them (see psapi.def). Roblox Studio's
 * StudioMCP.exe imports it.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "wb/minidll.h"
