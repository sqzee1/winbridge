/* shellinfo.h - shell32 asks the host through NtWbUnixCall(WB_UNIX_SHELL)
 * (phase 9).
 *
 * WB_SHELL_OPEN_URL hands an http, https or mailto URL to the host's
 * browser or mail program (src/wbcore/shellopen.c): $WB_BROWSER if set,
 * otherwise xdg-open, then wslview, then explorer.exe under WSL. The host
 * starts it detached and does not wait. Other schemes are refused here;
 * shell32 runs the handlers registered under HKEY_CLASSES_ROOT itself.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef WB_SHELLINFO_H
#define WB_SHELLINFO_H

#include <stdint.h>

#define WB_UNIX_SHELL 9

enum {
    WB_SHELL_OPEN_URL = 1,      /* wb_shell_url */
};

#define WB_SHELL_URL_MAX 8192

typedef struct {
    uint64_t url;               /* UTF-8, not NUL-terminated */
    uint32_t len;
    uint32_t error;             /* out: Win32 error, 0 on success */
} wb_shell_url;

#endif
