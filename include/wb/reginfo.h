/* reginfo.h - NT registry constants and information classes, shared by
 * the host configuration manager (src/wbcore/registry.c) and advapi32.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef WB_REGINFO_H
#define WB_REGINFO_H

#include "wb/nttypes.h"

#define STATUS_NO_MORE_ENTRIES   ((NTSTATUS)0x8000001A)
#define STATUS_KEY_DELETED       ((NTSTATUS)0xC000017C)
#ifndef STATUS_CANNOT_DELETE
#define STATUS_CANNOT_DELETE     ((NTSTATUS)0xC0000121)
#endif

#define REG_NONE                 0
#define REG_SZ                   1
#define REG_EXPAND_SZ            2
#define REG_BINARY               3
#define REG_DWORD                4
#define REG_DWORD_BIG_ENDIAN     5
#define REG_LINK                 6
#define REG_MULTI_SZ             7
#define REG_QWORD                11

#define REG_OPTION_NON_VOLATILE  0
#define REG_OPTION_VOLATILE      1
#define REG_CREATED_NEW_KEY      1
#define REG_OPENED_EXISTING_KEY  2

/* KEY_VALUE_INFORMATION_CLASS */
#define KeyValueBasicInformation   0   /* TitleIndex, Type, NameLength, Name[]                 (12) */
#define KeyValueFullInformation    1   /* TitleIndex, Type, DataOffset, DataLength, NameLength (20) */
#define KeyValuePartialInformation 2   /* TitleIndex, Type, DataLength, Data[]                 (12) */

/* KEY_INFORMATION_CLASS */
#define KeyBasicInformation 0          /* LastWriteTime, TitleIndex, NameLength, Name[]         (16) */
#define KeyNodeInformation  1          /* LWT, TitleIndex, ClassOffset, ClassLength, NameLength (24) */
#define KeyFullInformation  2          /* LWT, TitleIndex, ClassOffset, ClassLength, SubKeys,
                                          MaxNameLen, MaxClassLen, Values, MaxValueNameLen,
                                          MaxValueDataLen, Class[]                             (44) */
#define KeyNameInformation  3          /* NameLength, Name[] (full path)                        (4)  */

/* the one user of a WinBridge machine */
#define WB_USER_SID      "S-1-5-21-0-0-0-1000"
#define WB_USER_KEY_PATH "\\REGISTRY\\USER\\S-1-5-21-0-0-0-1000"

#endif
