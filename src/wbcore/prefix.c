/* prefix.c - the Windows "machine" of a WinBridge process: drive_c and
 * drive letters.
 *
 *   <prefix>/drive_c/                 C:\
 *   <prefix>/dosdevices/c:  -> ../drive_c
 *   <prefix>/dosdevices/z:  -> /
 *   <prefix>/dosdevices/<x>: -> anything you link (e.g. d: -> /mnt/d)
 *
 * The prefix is $WB_PREFIX or ~/.local/share/winbridge/default and is
 * created on first use with the usual Windows folder layout.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define _GNU_SOURCE
#include "wbcore.h"

#include <errno.h>
#include <limits.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define PREFIX_VERSION 1

static char prefix[PATH_MAX];
static char user_name[64];

const char *wb_prefix_dir(void) { return prefix; }
const char *wb_user_name(void)  { return user_name; }

static int mkdirs(const char *path)
{
    char tmp[PATH_MAX];
    snprintf(tmp, sizeof tmp, "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        if (mkdir(tmp, 0755) && errno != EEXIST) return -1;
        *p = '/';
    }
    return mkdir(tmp, 0755) && errno != EEXIST ? -1 : 0;
}

static void ensure_dir(const char *rel)
{
    char p[PATH_MAX + 256];
    snprintf(p, sizeof p, "%s/drive_c/%s", prefix, rel);
    mkdirs(p);
}

static void ensure_link(const char *name, const char *target)
{
    char p[PATH_MAX + 64];
    snprintf(p, sizeof p, "%s/dosdevices/%s", prefix, name);
    struct stat st;
    if (lstat(p, &st) != 0 && symlink(target, p) != 0) { /* drive simply stays unmapped */ }
}

int wb_prefix_init(void)
{
    const char *env = getenv("WB_PREFIX");
    if (env && *env) {
        snprintf(prefix, sizeof prefix, "%s", env);
    } else {
        const char *home = getenv("HOME");
        if (!home) { struct passwd *pw = getpwuid(getuid()); home = pw ? pw->pw_dir : "/tmp"; }
        snprintf(prefix, sizeof prefix, "%s/.local/share/winbridge/default", home);
    }
    if (prefix[0] != '/') {                          /* make it absolute */
        char cwd[PATH_MAX], tmp[PATH_MAX * 2];
        if (getcwd(cwd, sizeof cwd)) { snprintf(tmp, sizeof tmp, "%s/%s", cwd, prefix); snprintf(prefix, sizeof prefix, "%s", tmp); }
    }

    const char *u = getenv("USER");
    if (!u || !*u) { struct passwd *pw = getpwuid(getuid()); u = pw ? pw->pw_name : "user"; }
    if (!strcmp(u, "root")) u = "user";              /* "root" is not a typical Windows account name */
    snprintf(user_name, sizeof user_name, "%s", u);

    char p[PATH_MAX + 64];
    snprintf(p, sizeof p, "%s/dosdevices", prefix);
    if (mkdirs(p) < 0) return -1;
    ensure_link("c:", "../drive_c");
    ensure_link("z:", "/");

    static const char *const dirs[] = {
        "windows/system32", "windows/temp", "ProgramData", "Program Files", "Program Files (x86)",
        "users/Public",
    };
    for (size_t i = 0; i < sizeof dirs / sizeof *dirs; i++) ensure_dir(dirs[i]);
    static const char *const user_dirs[] = {
        "Desktop", "Documents", "Downloads", "AppData/Roaming", "AppData/Local/Temp",
    };
    for (size_t i = 0; i < sizeof user_dirs / sizeof *user_dirs; i++) {
        char rel[256];
        snprintf(rel, sizeof rel, "users/%s/%s", user_name, user_dirs[i]);
        ensure_dir(rel);
    }

    snprintf(p, sizeof p, "%s/.version", prefix);
    FILE *f = fopen(p, "r");
    if (!f) {
        f = fopen(p, "w");
        if (f) { fprintf(f, "%d\n", PREFIX_VERSION); fclose(f); }
    } else {
        fclose(f);   /* future: migrate older prefixes here */
    }
    return 0;
}
