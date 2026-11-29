/* path.c - NT path <-> Unix path translation.
 *
 * Phase 3 namespace (phase 5 replaces it with the full prefix + drives):
 *   \??\Z:\<path>                    -> /<path>        (whole Unix filesystem)
 *   \??\C:\windows\system32\<file>   -> <builtin dir>/<file, lowercased>
 * Anything else is STATUS_OBJECT_PATH_NOT_FOUND for now.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define _GNU_SOURCE
#include "wbcore.h"

#include <ctype.h>
#include <libgen.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

const char *wb_builtin_dir(void)
{
    static char dir[PATH_MAX];
    if (dir[0]) return dir;
    const char *env = getenv("WB_DLL_PATH");
    if (env) {
        snprintf(dir, sizeof dir, "%s", env);
        return dir;
    }
    char exe[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n <= 0) { snprintf(dir, sizeof dir, "."); return dir; }
    exe[n] = '\0';
    snprintf(dir, sizeof dir, "%s/lib/x86_64-windows", dirname(exe));
    return dir;
}

/* UTF-16 -> UTF-8 (surrogate pairs supported). Returns length or -1. */
int wb_utf16_to_utf8(const WCHAR *in, size_t n, char *out, size_t outsz)
{
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        uint32_t c = in[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < n && in[i + 1] >= 0xDC00 && in[i + 1] < 0xE000)
            c = 0x10000 + ((c - 0xD800) << 10) + (in[++i] - 0xDC00);
        char b[4];
        int k;
        if (c < 0x80)        { b[0] = (char)c; k = 1; }
        else if (c < 0x800)  { b[0] = (char)(0xC0 | c >> 6); b[1] = (char)(0x80 | (c & 63)); k = 2; }
        else if (c < 0x10000){ b[0] = (char)(0xE0 | c >> 12); b[1] = (char)(0x80 | ((c >> 6) & 63)); b[2] = (char)(0x80 | (c & 63)); k = 3; }
        else                 { b[0] = (char)(0xF0 | c >> 18); b[1] = (char)(0x80 | ((c >> 12) & 63)); b[2] = (char)(0x80 | ((c >> 6) & 63)); b[3] = (char)(0x80 | (c & 63)); k = 4; }
        if (o + (size_t)k >= outsz) return -1;
        memcpy(out + o, b, (size_t)k);
        o += (size_t)k;
    }
    out[o] = '\0';
    return (int)o;
}

/* UTF-8 -> UTF-16 (no validation beyond structure). Returns code units or -1. */
int wb_utf8_to_utf16(const char *in, WCHAR *out, size_t outsz)
{
    size_t o = 0;
    const unsigned char *p = (const unsigned char *)in;
    while (*p) {
        uint32_t c;
        if (*p < 0x80) c = *p++;
        else if ((*p & 0xE0) == 0xC0 && p[1]) { c = (uint32_t)(*p & 0x1F) << 6 | (p[1] & 0x3F); p += 2; }
        else if ((*p & 0xF0) == 0xE0 && p[1] && p[2]) { c = (uint32_t)(*p & 0x0F) << 12 | (uint32_t)(p[1] & 0x3F) << 6 | (p[2] & 0x3F); p += 3; }
        else if ((*p & 0xF8) == 0xF0 && p[1] && p[2] && p[3]) {
            c = (uint32_t)(*p & 0x07) << 18 | (uint32_t)(p[1] & 0x3F) << 12 | (uint32_t)(p[2] & 0x3F) << 6 | (p[3] & 0x3F); p += 4;
        } else { c = 0xFFFD; p++; }
        if (c >= 0x10000) {
            if (o + 2 >= outsz) return -1;
            c -= 0x10000;
            out[o++] = (WCHAR)(0xD800 + (c >> 10));
            out[o++] = (WCHAR)(0xDC00 + (c & 0x3FF));
        } else {
            if (o + 1 >= outsz) return -1;
            out[o++] = (WCHAR)c;
        }
    }
    out[o] = 0;
    return (int)o;
}

NTSTATUS wb_nt_path_to_unix(const OBJECT_ATTRIBUTES *oa, char *out, size_t outsz)
{
    if (!oa || !oa->ObjectName || !oa->ObjectName->Buffer) return STATUS_OBJECT_NAME_INVALID;
    if (oa->RootDirectory) return STATUS_NOT_IMPLEMENTED; /* relative opens: phase 5 */

    char path[PATH_MAX];
    if (wb_utf16_to_utf8(oa->ObjectName->Buffer, oa->ObjectName->Length / 2, path, sizeof path) < 0)
        return STATUS_OBJECT_NAME_INVALID;

    const char *p = path;
    if (!strncmp(p, "\\??\\", 4) || !strncmp(p, "\\\\?\\", 4)) p += 4;
    else return STATUS_OBJECT_PATH_NOT_FOUND;          /* only DOS-device paths for now */

    if (!isalpha((unsigned char)p[0]) || p[1] != ':' || (p[2] != '\\' && p[2] != '\0'))
        return STATUS_OBJECT_PATH_NOT_FOUND;
    char drive = (char)tolower((unsigned char)p[0]);
    const char *rest = p[2] ? p + 3 : p + 2;

    if (drive == 'z') {
        if (snprintf(out, outsz, "/%s", rest) >= (int)outsz) return STATUS_OBJECT_NAME_INVALID;
    } else if (drive == 'c' && !strncasecmp(rest, "windows\\system32\\", 17)) {
        if (snprintf(out, outsz, "%s/%s", wb_builtin_dir(), rest + 17) >= (int)outsz) return STATUS_OBJECT_NAME_INVALID;
        /* builtin DLL files are lowercase on disk */
        for (char *q = out + strlen(wb_builtin_dir()) + 1; *q; q++) *q = (char)tolower((unsigned char)*q);
    } else {
        return STATUS_OBJECT_PATH_NOT_FOUND;            /* drive_c prefix: phase 5 */
    }
    for (char *q = out; *q; q++) if (*q == '\\') *q = '/';
    return STATUS_SUCCESS;
}

/* /home/x/app.exe -> Z:\home\x\app.exe */
int wb_unix_to_dos_path(const char *unix_path, char *out, size_t outsz)
{
    char abs[PATH_MAX];
    if (!realpath(unix_path, abs)) snprintf(abs, sizeof abs, "%s", unix_path);
    if (snprintf(out, outsz, "Z:%s", abs) >= (int)outsz) return -1;
    for (char *q = out; *q; q++) if (*q == '/') *q = '\\';
    return 0;
}
