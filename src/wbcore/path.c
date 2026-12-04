/* path.c - NT path <-> Unix path translation.
 *
 *   \??\X:\a\b       -> <prefix>/dosdevices/x:/a/b   (case-insensitive lookup)
 *   \??\C:\windows\system32\<file>: WinBridge's builtin DLL when one exists
 *   \??\NUL          -> /dev/null
 *   \??\CON, CONOUT$ -> /dev/tty
 * plus opens relative to a directory handle (OBJECT_ATTRIBUTES.RootDirectory).
 *
 * Case-insensitivity: each component is tried as given, then matched
 * against the directory listing ignoring case. A missing last component
 * keeps the caller's spelling (for creation).
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define _GNU_SOURCE
#include "wbcore.h"

#include <ctype.h>
#include <dirent.h>
#include <libgen.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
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
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);   /* a " (deleted)" suffix leaves dirname alone */
    if (n <= 0) { snprintf(dir, sizeof dir, "."); return dir; }
    exe[n] = '\0';
    snprintf(dir, sizeof dir, "%s/lib/x86_64-windows", dirname(exe));
    return dir;
}

/* /proc/self/exe, minus the " (deleted)" the kernel appends once the binary
 * was rebuilt under a running process: children and the wbserver then start
 * from the binary now on disk (execve of the suffixed name fails with ENOENT,
 * and the new process died at once with code 127). */
int wb_self_exe(char *buf, size_t size)
{
    const char *host = getenv("WB_HOST_EXE");      /* we run through an exe-named alias (main.c) */
    if (host && *host && strlen(host) < size && access(host, X_OK) == 0) {
        memcpy(buf, host, strlen(host) + 1);
        return 0;
    }
    ssize_t n = readlink("/proc/self/exe", buf, size - 1);
    if (n <= 0) return -1;
    buf[n] = '\0';
    static const char del[] = " (deleted)";
    size_t dl = sizeof del - 1;
    if ((size_t)n > dl && !strcmp(buf + n - dl, del) && access(buf, X_OK) != 0) {
        buf[n - dl] = '\0';
        if (access(buf, X_OK) != 0) { memcpy(buf, "/proc/self/exe", 15); }   /* removed for good: run the old inode */
    }
    return 0;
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

/* UTF-8 -> UTF-16. Returns code units or -1. */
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

/* Append one component to `path`, matching case-insensitively when the
 * exact name does not exist. Returns 0 found, 1 not found (spelling kept). */
static int append_ci(char *path, size_t cap, const char *comp)
{
    size_t len = strlen(path);
    int need_slash = len && path[len - 1] != '/';
    if (len + need_slash + strlen(comp) + 1 > cap) return -1;
    char *tail = path + len + need_slash;
    if (need_slash) path[len] = '/';
    strcpy(tail, comp);

    struct stat st;
    if (lstat(path, &st) == 0) return 0;

    *(need_slash ? tail - 1 : tail) = 0;             /* back to the parent */
    DIR *d = opendir(len ? path : "/");
    if (need_slash) path[len] = '/';
    strcpy(tail, comp);
    if (!d) return 1;
    struct dirent *de;
    int found = 1;
    while ((de = readdir(d))) {
        if (!strcasecmp(de->d_name, comp)) {         /* ASCII case folding; non-ASCII must match exactly */
            strcpy(tail, de->d_name);
            found = 0;
            break;
        }
    }
    closedir(d);
    return found;
}

/* Resolve the components of a backslash-separated relative path under
 * `base`. missing_parent is set when a non-final component is absent. */
static NTSTATUS resolve_under(const char *base, const char *rel, char *out, size_t cap)
{
    if (snprintf(out, cap, "%s", base) >= (int)cap) return STATUS_OBJECT_NAME_INVALID;
    char comp[NAME_MAX + 1];
    const char *p = rel;
    while (*p) {
        while (*p == '\\' || *p == '/') p++;
        if (!*p) break;
        const char *e = p;
        while (*e && *e != '\\' && *e != '/') e++;
        size_t n = (size_t)(e - p);
        if (n > NAME_MAX) return STATUS_OBJECT_NAME_INVALID;
        memcpy(comp, p, n);
        comp[n] = 0;
        p = e;
        if (!strcmp(comp, ".")) continue;
        if (!strcmp(comp, "..")) {                    /* never climb above the drive root */
            char *s = strrchr(out, '/');
            if (s && (size_t)(s - out) >= strlen(base)) *s = 0;
            continue;
        }
        int r = append_ci(out, cap, comp);
        if (r < 0) return STATUS_OBJECT_NAME_INVALID;
        if (r == 1) {
            while (*p == '\\' || *p == '/') p++;
            if (*p) return STATUS_OBJECT_PATH_NOT_FOUND; /* a parent directory is missing */
        }
    }
    return STATUS_SUCCESS;
}

NTSTATUS wb_nt_path_to_unix(const OBJECT_ATTRIBUTES *oa, char *out, size_t outsz)
{
    if (!oa || !oa->ObjectName || !oa->ObjectName->Buffer) return STATUS_OBJECT_NAME_INVALID;

    char path[PATH_MAX];
    if (wb_utf16_to_utf8(oa->ObjectName->Buffer, oa->ObjectName->Length / 2, path, sizeof path) < 0)
        return STATUS_OBJECT_NAME_INVALID;

    if (oa->RootDirectory) {                          /* relative to an open directory */
        NTSTATUS st;
        wb_object *dir = wb_handle_ref(oa->RootDirectory, WB_OBJ_FILE, &st);
        if (!dir) return st;
        if (!dir->u.file.path || !dir->u.file.is_dir) { wb_obj_release(dir); return STATUS_INVALID_HANDLE; }
        st = resolve_under(dir->u.file.path, path, out, outsz);
        wb_obj_release(dir);
        return st;
    }

    const char *p = path;
    if (!strncmp(p, "\\??\\", 4) || !strncmp(p, "\\\\?\\", 4) || !strncmp(p, "\\DosDevices\\", 12))
        p += p[1] == 'D' ? 12 : 4;
    else
        return STATUS_OBJECT_PATH_NOT_FOUND;          /* \Device\..., \Registry: not files */

    if (!strcasecmp(p, "NUL")) { snprintf(out, outsz, "/dev/null"); return STATUS_SUCCESS; }
    if (!strcasecmp(p, "CON") || !strcasecmp(p, "CONOUT$") || !strcasecmp(p, "CONIN$")) {
        snprintf(out, outsz, "/dev/tty");
        return STATUS_SUCCESS;
    }

    if (!isalpha((unsigned char)p[0]) || p[1] != ':' || (p[2] != '\\' && p[2] != '\0'))
        return STATUS_OBJECT_PATH_NOT_FOUND;
    char drive = (char)tolower((unsigned char)p[0]);
    const char *rest = p[2] ? p + 3 : p + 2;

    /* WinBridge's own DLLs stand in for C:\windows\system32\*.dll */
    if (drive == 'c' && !strncasecmp(rest, "windows\\system32\\", 17) && !strchr(rest + 17, '\\')) {
        char b[PATH_MAX];
        snprintf(b, sizeof b, "%s/%s", wb_builtin_dir(), rest + 17);
        for (char *q = b + strlen(wb_builtin_dir()) + 1; *q; q++) *q = (char)tolower((unsigned char)*q);
        if (access(b, F_OK) == 0) {
            if (snprintf(out, outsz, "%s", b) >= (int)outsz) return STATUS_OBJECT_NAME_INVALID;
            return STATUS_SUCCESS;
        }
    }

    char root[PATH_MAX];
    snprintf(root, sizeof root, "%s/dosdevices/%c:", wb_prefix_dir(), drive);
    struct stat st;
    if (stat(root, &st) != 0) return STATUS_OBJECT_PATH_NOT_FOUND;   /* no such drive */
    return resolve_under(root, rest, out, outsz);
}

/* Unix path -> DOS path: inside drive_c -> C:\..., anything else -> Z:\... */
int wb_unix_to_dos_path(const char *unix_path, char *out, size_t outsz)
{
    char abs[PATH_MAX], drive_c[PATH_MAX];
    if (!realpath(unix_path, abs)) snprintf(abs, sizeof abs, "%s", unix_path);
    char tmp[PATH_MAX + 16];
    snprintf(tmp, sizeof tmp, "%s/drive_c", wb_prefix_dir());
    if (!realpath(tmp, drive_c)) snprintf(drive_c, sizeof drive_c, "%s", tmp);

    size_t n = strlen(drive_c);
    int r;
    if (!strncmp(abs, drive_c, n) && (abs[n] == '/' || abs[n] == 0))
        r = snprintf(out, outsz, "C:%s", abs[n] ? abs + n : "/");
    else
        r = snprintf(out, outsz, "Z:%s", abs);
    if (r >= (int)outsz) return -1;
    for (char *q = out; *q; q++) if (*q == '/') *q = '\\';
    return 0;
}
