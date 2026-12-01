/* registry.c - the configuration manager: registry keys and values.
 *
 *   \REGISTRY\MACHINE                      <prefix>/system.reg   (HKLM)
 *   \REGISTRY\USER\S-1-5-21-0-0-0-1000     <prefix>/user.reg     (HKCU)
 *
 * Names keep their case and compare case-insensitively. Subkeys are kept
 * sorted (enumeration order, as Windows), values in creation order. Hives
 * load on first use and are written back on NtFlushKey, when a client
 * process disconnects and when the server exits
 * (temp file + rename). Volatile keys are never written.
 *
 * This engine runs only inside the wbserver: the wbr_Nt*Key functions
 * below work on handles of the server process, and registry_client.c
 * forwards every process's Nt*Key services to them, so all processes of
 * the prefix see one registry.
 *
 * File format (text, one key per [section]):
 *   WINBRIDGE REGISTRY 1
 *   [Software\Microsoft\Windows NT\CurrentVersion] <last write, 100 ns since 1601>
 *   "ProductName"=sz:"Windows 10 Pro"
 *   "CurrentMajorVersionNumber"=dword:0000000a
 *   @=sz:"default value"
 *   "Blob"=hex(3):01,02,ff
 *
 * Not yet: security descriptors, symbolic links, change notifications,
 * transactions.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define _GNU_SOURCE
#include "wbcore.h"
#include "wb/reginfo.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    WCHAR   *name;
    uint16_t nlen;              /* chars */
    uint32_t type;
    uint8_t *data;
    uint32_t size;
} rvalue;

typedef struct rkey {
    WCHAR   *name;
    uint16_t nlen;
    struct rkey *parent;
    struct rkey **subs;
    size_t   nsubs, capsubs;
    rvalue  *vals;
    size_t   nvals, capvals;
    WCHAR   *cls;
    uint16_t clen;
    int64_t  modified;
    int      volatile_;
    int      deleted;
    int      refs;              /* open handles */
    int      hive;              /* 0 machine, 1 user, -1 not in a hive */
} rkey;

enum { HIVE_MACHINE, HIVE_USER, NHIVES };

static pthread_mutex_t reg_lock = PTHREAD_MUTEX_INITIALIZER;
static rkey *root;
static rkey *hive_root[NHIVES];
static int hive_dirty[NHIVES];
static int loaded;
static const char *const hive_file[NHIVES] = { "system.reg", "user.reg" };

/* ------------------------------------------------------------------ */
/* names                                                               */

static WCHAR fold(WCHAR c) { return (c >= 'a' && c <= 'z') ? (WCHAR)(c - 32) : c; }

static int name_cmp(const WCHAR *a, size_t la, const WCHAR *b, size_t lb)
{
    size_t n = la < lb ? la : lb;
    for (size_t i = 0; i < n; i++) {
        WCHAR x = fold(a[i]), y = fold(b[i]);
        if (x != y) return x < y ? -1 : 1;
    }
    return la < lb ? -1 : la > lb;
}

static WCHAR *wdup(const WCHAR *s, size_t n)
{
    WCHAR *d = malloc((n + 1) * sizeof(WCHAR));
    if (!d) return NULL;
    memcpy(d, s, n * sizeof(WCHAR));
    d[n] = 0;
    return d;
}

static int64_t now_nt(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    LARGE_INTEGER t;
    wb_unix_time_to_nt(&ts, &t);
    return t.QuadPart;
}

static void touch(rkey *k)
{
    k->modified = now_nt();
    if (k->hive >= 0 && !k->volatile_) hive_dirty[k->hive] = 1;
}

/* ------------------------------------------------------------------ */
/* tree                                                                */

static rkey *find_sub(rkey *k, const WCHAR *name, size_t n, size_t *pos)
{
    size_t lo = 0, hi = k->nsubs;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        int c = name_cmp(name, n, k->subs[mid]->name, k->subs[mid]->nlen);
        if (!c) { if (pos) *pos = mid; return k->subs[mid]; }
        if (c < 0) hi = mid; else lo = mid + 1;
    }
    if (pos) *pos = lo;
    return NULL;
}

static rkey *add_sub(rkey *k, const WCHAR *name, size_t n, int volatile_)
{
    size_t pos;
    rkey *e = find_sub(k, name, n, &pos);
    if (e) return e;
    if (k->nsubs == k->capsubs) {
        size_t cap = k->capsubs ? k->capsubs * 2 : 4;
        rkey **s = realloc(k->subs, cap * sizeof *s);
        if (!s) return NULL;
        k->subs = s;
        k->capsubs = cap;
    }
    rkey *c = calloc(1, sizeof *c);
    if (!c || !(c->name = wdup(name, n))) { free(c); return NULL; }
    c->nlen = (uint16_t)n;
    c->parent = k;
    c->hive = k->hive;
    c->volatile_ = volatile_ || k->volatile_;
    c->modified = now_nt();
    memmove(k->subs + pos + 1, k->subs + pos, (k->nsubs - pos) * sizeof *k->subs);
    k->subs[pos] = c;
    k->nsubs++;
    touch(c);
    return c;
}

static rvalue *find_val(rkey *k, const WCHAR *name, size_t n)
{
    for (size_t i = 0; i < k->nvals; i++)
        if (!name_cmp(name, n, k->vals[i].name, k->vals[i].nlen)) return &k->vals[i];
    return NULL;
}

static int set_val(rkey *k, const WCHAR *name, size_t n, uint32_t type, const void *data, uint32_t size)
{
    uint8_t *copy = malloc(size ? size : 1);
    if (!copy) return -1;
    memcpy(copy, data, size);
    rvalue *v = find_val(k, name, n);
    if (!v) {
        if (k->nvals == k->capvals) {
            size_t cap = k->capvals ? k->capvals * 2 : 4;
            rvalue *nv = realloc(k->vals, cap * sizeof *nv);
            if (!nv) { free(copy); return -1; }
            k->vals = nv;
            k->capvals = cap;
        }
        v = &k->vals[k->nvals++];
        v->name = wdup(name, n);
        v->nlen = (uint16_t)n;
        v->data = NULL;
    }
    free(v->data);
    v->type = type;
    v->data = copy;
    v->size = size;
    touch(k);
    return 0;
}

static void free_key(rkey *k)
{
    for (size_t i = 0; i < k->nvals; i++) { free(k->vals[i].name); free(k->vals[i].data); }
    free(k->vals);
    free(k->subs);
    free(k->cls);
    free(k->name);
    free(k);
}

static rkey *new_root(const char *name, int hive)
{
    rkey *k = calloc(1, sizeof *k);
    WCHAR w[64];
    int n = wb_utf8_to_utf16(name, w, 64);
    k->name = wdup(w, (size_t)n);
    k->nlen = (uint16_t)n;
    k->hive = hive;
    k->modified = now_nt();
    return k;
}

/* "a\b\c" (UTF-8) under k, creating keys. Used for defaults and loading. */
static rkey *create_path(rkey *k, const char *path)
{
    WCHAR w[1024];
    int n = wb_utf8_to_utf16(path, w, 1024);
    if (n < 0) return NULL;
    int s = 0;
    for (int i = 0; i <= n; i++) {
        if (i == n || w[i] == '\\') {
            if (i > s && !(k = add_sub(k, w + s, (size_t)(i - s), 0))) return NULL;
            s = i + 1;
        }
    }
    return k;
}

/* ------------------------------------------------------------------ */
/* hive files                                                          */

static void put_escaped(FILE *f, const char *s)
{
    for (; *s; s++) {
        if (*s == '"' || *s == '\\') { fputc('\\', f); fputc(*s, f); }
        else if (*s == '\n') fputs("\\n", f);
        else if (*s == '\r') fputs("\\r", f);
        else fputc(*s, f);
    }
}

/* REG_SZ/EXPAND_SZ data that is a clean NUL-terminated UTF-16 string */
static int clean_string(const rvalue *v)
{
    if ((v->type != REG_SZ && v->type != REG_EXPAND_SZ) || v->size < 2 || (v->size & 1)) return 0;
    const WCHAR *w = (const WCHAR *)v->data;
    size_t n = v->size / 2;
    if (w[n - 1]) return 0;
    for (size_t i = 0; i + 1 < n; i++) if (!w[i]) return 0;
    return 1;
}

static void write_key(FILE *f, rkey *k, char *path, size_t plen)
{
    if (k->volatile_) return;
    if (plen) {
        fprintf(f, "\n[%s] %lld\n", path, (long long)k->modified);
        for (size_t i = 0; i < k->nvals; i++) {
            rvalue *v = &k->vals[i];
            char name[16384 * 3 + 4];
            if (!v->nlen) fputs("@=", f);
            else {
                wb_utf16_to_utf8(v->name, v->nlen, name, sizeof name);
                fputc('"', f); put_escaped(f, name); fputs("\"=", f);
            }
            if (clean_string(v)) {
                char *s = malloc(v->size * 2 + 4);
                wb_utf16_to_utf8((const WCHAR *)v->data, v->size / 2 - 1, s, v->size * 2 + 4);
                fputs(v->type == REG_SZ ? "sz:\"" : "expand:\"", f);
                put_escaped(f, s);
                fputs("\"\n", f);
                free(s);
            } else if (v->type == REG_DWORD && v->size == 4) {
                fprintf(f, "dword:%08x\n", *(uint32_t *)v->data);
            } else if (v->type == REG_QWORD && v->size == 8) {
                fprintf(f, "qword:%016llx\n", (unsigned long long)*(uint64_t *)v->data);
            } else {
                fprintf(f, "hex(%x):", v->type);
                for (uint32_t b = 0; b < v->size; b++) fprintf(f, b ? ",%02x" : "%02x", v->data[b]);
                fputc('\n', f);
            }
        }
    }
    for (size_t i = 0; i < k->nsubs; i++) {
        char name[1024];
        int n = wb_utf16_to_utf8(k->subs[i]->name, k->subs[i]->nlen, name, sizeof name);
        if (n < 0 || plen + (size_t)n + 2 >= 32768) continue;
        size_t np = plen;
        if (np) path[np++] = '\\';
        memcpy(path + np, name, (size_t)n + 1);
        write_key(f, k->subs[i], path, np + (size_t)n);
        path[plen] = 0;
    }
}

static void save_hive(int h)
{
    char file[4200], tmp[4210];
    snprintf(file, sizeof file, "%s/%s", wb_prefix_dir(), hive_file[h]);
    snprintf(tmp, sizeof tmp, "%s.tmp.%d", file, (int)getpid());
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    fputs("WINBRIDGE REGISTRY 1\n", f);
    char *path = calloc(1, 32768);
    if (path) write_key(f, hive_root[h], path, 0);
    free(path);
    if (fclose(f) == 0 && rename(tmp, file) == 0) hive_dirty[h] = 0;
    else unlink(tmp);
}

static size_t unescape(const char *s, char *out, size_t cap, const char **end)
{
    size_t o = 0;
    for (; *s && *s != '"'; s++) {
        char c = *s;
        if (c == '\\' && s[1]) { s++; c = *s == 'n' ? '\n' : *s == 'r' ? '\r' : *s; }
        if (o + 1 < cap) out[o++] = c;
    }
    out[o] = 0;
    if (end) *end = *s == '"' ? s + 1 : s;
    return o;
}

static void load_hive(int h)
{
    char file[4200];
    snprintf(file, sizeof file, "%s/%s", wb_prefix_dir(), hive_file[h]);
    FILE *f = fopen(file, "r");
    if (!f) return;
    size_t cap = 1 << 16;
    char *line = malloc(cap), *buf = malloc(cap);
    WCHAR *wbuf = malloc(cap * sizeof(WCHAR));
    rkey *cur = NULL;
    int64_t cur_mod = 0;
    while (line && buf && wbuf && fgets(line, (int)cap, f)) {
        size_t len = strlen(line);
        while (len && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = 0;
        if (line[0] == '[') {
            char *close = strrchr(line, ']');
            if (!close) { cur = NULL; continue; }
            *close = 0;
            cur = create_path(hive_root[h], line + 1);
            cur_mod = strtoll(close + 1, NULL, 10);
            if (cur) cur->modified = cur_mod;
            continue;
        }
        if (!cur || (line[0] != '"' && line[0] != '@')) continue;
        const char *p;
        WCHAR wname[16384];
        int wn = 0;
        if (line[0] == '@') p = line + 1;
        else {
            unescape(line + 1, buf, cap, &p);
            wn = wb_utf8_to_utf16(buf, wname, 16384);
            if (wn < 0) continue;
        }
        if (*p++ != '=') continue;
        if (!strncmp(p, "sz:\"", 4) || !strncmp(p, "expand:\"", 8)) {
            uint32_t type = p[0] == 's' ? REG_SZ : REG_EXPAND_SZ;
            unescape(p + (type == REG_SZ ? 4 : 8), buf, cap, NULL);
            int n = wb_utf8_to_utf16(buf, wbuf, cap);
            if (n >= 0) set_val(cur, wname, (size_t)wn, type, wbuf, (uint32_t)(n + 1) * 2);
        } else if (!strncmp(p, "dword:", 6)) {
            uint32_t v = (uint32_t)strtoul(p + 6, NULL, 16);
            set_val(cur, wname, (size_t)wn, REG_DWORD, &v, 4);
        } else if (!strncmp(p, "qword:", 6)) {
            uint64_t v = strtoull(p + 6, NULL, 16);
            set_val(cur, wname, (size_t)wn, REG_QWORD, &v, 8);
        } else if (!strncmp(p, "hex(", 4)) {
            char *e;
            uint32_t type = (uint32_t)strtoul(p + 4, &e, 16);
            if (strncmp(e, "):", 2)) continue;
            uint32_t n = 0;
            for (const char *q = e + 2; *q && n < cap; ) {
                buf[n++] = (char)strtoul(q, &e, 16);
                if (e == q) break;
                q = *e == ',' ? e + 1 : e;
            }
            set_val(cur, wname, (size_t)wn, type, buf, n);
        }
        cur->modified = cur_mod;         /* set_val stamped "now": keep the saved time */
    }
    free(line); free(buf); free(wbuf);
    fclose(f);
    hive_dirty[h] = 0;
}

/* ------------------------------------------------------------------ */
/* defaults (a fresh Windows 10 machine)                               */

static void set_sz(rkey *k, const char *name, const char *value, uint32_t type)
{
    WCHAR wn[256], wv[1024];
    int n = wb_utf8_to_utf16(name, wn, 256), v = wb_utf8_to_utf16(value, wv, 1024);
    if (n >= 0 && v >= 0) set_val(k, wn, (size_t)n, type, wv, (uint32_t)(v + 1) * 2);
}

static void set_dword(rkey *k, const char *name, uint32_t value)
{
    WCHAR wn[256];
    int n = wb_utf8_to_utf16(name, wn, 256);
    if (n >= 0) set_val(k, wn, (size_t)n, REG_DWORD, &value, 4);
}

static void cpu_info(char *name, size_t cap, uint32_t *mhz)
{
    snprintf(name, cap, "x86-64 processor");
    *mhz = 3000;
    FILE *f = fopen("/proc/cpuinfo", "r");
    if (!f) return;
    char line[512];
    int got_name = 0, got_mhz = 0;
    while (fgets(line, sizeof line, f) && !(got_name && got_mhz)) {
        char *colon = strchr(line, ':');
        if (!colon) continue;
        char *v = colon + 1;
        while (*v == ' ') v++;
        v[strcspn(v, "\n")] = 0;
        if (!got_name && !strncmp(line, "model name", 10)) { snprintf(name, cap, "%s", v); got_name = 1; }
        if (!got_mhz && !strncmp(line, "cpu MHz", 7)) { *mhz = (uint32_t)atoi(v); got_mhz = 1; }
    }
    fclose(f);
}

static void machine_defaults(rkey *m)
{
    char host[64] = "WINBRIDGE";
    if (gethostname(host, sizeof host - 1) == 0)
        for (char *p = host; *p; p++) if (*p >= 'a' && *p <= 'z') *p -= 32;

    rkey *cv = create_path(m, "Software\\Microsoft\\Windows NT\\CurrentVersion");
    set_sz(cv, "ProductName", "Windows 10 Pro", REG_SZ);
    set_sz(cv, "EditionID", "Professional", REG_SZ);
    set_sz(cv, "InstallationType", "Client", REG_SZ);
    set_sz(cv, "CurrentVersion", "6.3", REG_SZ);
    set_sz(cv, "CurrentBuild", "19045", REG_SZ);
    set_sz(cv, "CurrentBuildNumber", "19045", REG_SZ);
    set_dword(cv, "CurrentMajorVersionNumber", 10);
    set_dword(cv, "CurrentMinorVersionNumber", 0);
    set_sz(cv, "DisplayVersion", "22H2", REG_SZ);
    set_sz(cv, "ReleaseId", "2009", REG_SZ);
    set_dword(cv, "UBR", 3803);
    set_sz(cv, "SystemRoot", "C:\\windows", REG_SZ);
    set_sz(cv, "RegisteredOwner", wb_user_name(), REG_SZ);
    set_sz(cv, "RegisteredOrganization", "", REG_SZ);

    rkey *wcv = create_path(m, "Software\\Microsoft\\Windows\\CurrentVersion");
    set_sz(wcv, "ProgramFilesDir", "C:\\Program Files", REG_SZ);
    set_sz(wcv, "ProgramFilesDir (x86)", "C:\\Program Files (x86)", REG_SZ);
    set_sz(wcv, "CommonFilesDir", "C:\\Program Files\\Common Files", REG_SZ);
    set_sz(wcv, "ProgramW6432Dir", "C:\\Program Files", REG_SZ);
    create_path(m, "Software\\Classes");
    create_path(m, "Software\\Wow6432Node");

    rkey *cn = create_path(m, "System\\CurrentControlSet\\Control\\ComputerName\\ComputerName");
    set_sz(cn, "ComputerName", host, REG_SZ);
    rkey *env = create_path(m, "System\\CurrentControlSet\\Control\\Session Manager\\Environment");
    set_sz(env, "OS", "Windows_NT", REG_SZ);
    set_sz(env, "Path", "%SystemRoot%\\system32;%SystemRoot%;%SystemRoot%\\System32\\Wbem", REG_EXPAND_SZ);
    set_sz(env, "PATHEXT", ".COM;.EXE;.BAT;.CMD", REG_SZ);
    set_sz(env, "PROCESSOR_ARCHITECTURE", "AMD64", REG_SZ);
    set_sz(env, "TEMP", "%SystemRoot%\\TEMP", REG_EXPAND_SZ);
    set_sz(env, "TMP", "%SystemRoot%\\TEMP", REG_EXPAND_SZ);
    set_sz(env, "windir", "%SystemRoot%", REG_EXPAND_SZ);

    char cpu[256];
    uint32_t mhz;
    cpu_info(cpu, sizeof cpu, &mhz);
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    for (long i = 0; i < n && i < 64; i++) {
        char path[128];
        snprintf(path, sizeof path, "Hardware\\Description\\System\\CentralProcessor\\%ld", i);
        rkey *c = create_path(m, path);
        set_sz(c, "ProcessorNameString", cpu, REG_SZ);
        set_sz(c, "Identifier", "Intel64 Family 6 Model 0 Stepping 0", REG_SZ);
        set_sz(c, "VendorIdentifier", strstr(cpu, "AMD") ? "AuthenticAMD" : "GenuineIntel", REG_SZ);
        set_dword(c, "~MHz", mhz);
    }
}

static void user_defaults(rkey *u)
{
    char tmp[512];
    create_path(u, "Software\\Microsoft\\Windows\\CurrentVersion");
    create_path(u, "Software\\Classes");
    create_path(u, "Control Panel\\Desktop");
    rkey *env = create_path(u, "Environment");
    snprintf(tmp, sizeof tmp, "%%USERPROFILE%%\\AppData\\Local\\Temp");
    set_sz(env, "TEMP", tmp, REG_EXPAND_SZ);
    set_sz(env, "TMP", tmp, REG_EXPAND_SZ);
    rkey *intl = create_path(u, "Control Panel\\International");
    set_sz(intl, "LocaleName", "en-US", REG_SZ);
    set_sz(intl, "sDecimal", ".", REG_SZ);
}

/* called with reg_lock held */
static void ensure_loaded(void)
{
    if (loaded) return;
    loaded = 1;
    root = new_root("REGISTRY", -1);
    rkey *machine = add_sub(root, (const WCHAR *)u"MACHINE", 7, 0);
    rkey *users = add_sub(root, (const WCHAR *)u"USER", 4, 0);
    machine->hive = HIVE_MACHINE;
    WCHAR sid[64];
    int n = wb_utf8_to_utf16(WB_USER_SID, sid, 64);
    rkey *user = add_sub(users, sid, (size_t)n, 0);
    user->hive = HIVE_USER;
    hive_root[HIVE_MACHINE] = machine;
    hive_root[HIVE_USER] = user;

    for (int h = 0; h < NHIVES; h++) {
        char file[4200];
        snprintf(file, sizeof file, "%s/%s", wb_prefix_dir(), hive_file[h]);
        if (access(file, R_OK) == 0) load_hive(h);
        else {
            if (h == HIVE_MACHINE) machine_defaults(machine); else user_defaults(user);
            hive_dirty[h] = 1;                       /* a fresh hive is written on first save */
        }
    }
}

void wb_registry_save(void)
{
    pthread_mutex_lock(&reg_lock);
    if (loaded)
        for (int h = 0; h < NHIVES; h++) if (hive_dirty[h]) save_hive(h);
    pthread_mutex_unlock(&reg_lock);
}

int wb_registry_dirty(void)
{
    int d = 0;
    pthread_mutex_lock(&reg_lock);
    if (loaded)
        for (int h = 0; h < NHIVES; h++) d |= hive_dirty[h];
    pthread_mutex_unlock(&reg_lock);
    return d;
}

/* ------------------------------------------------------------------ */
/* handles                                                             */

void wb_key_release(wb_object *o)
{
    pthread_mutex_lock(&reg_lock);
    rkey *k = o->u.key.key;
    if (k && --k->refs == 0 && k->deleted) free_key(k);
    pthread_mutex_unlock(&reg_lock);
}

static NTSTATUS key_from_handle(HANDLE h, rkey **out)
{
    NTSTATUS st;
    wb_object *o = wb_handle_ref(h, WB_OBJ_KEY, &st);
    if (!o) return st;
    *out = o->u.key.key;
    wb_obj_release(o);                 /* the key stays alive: the handle table holds a ref */
    return (*out)->deleted ? STATUS_KEY_DELETED : STATUS_SUCCESS;
}

static NTSTATUS publish(rkey *k, PHANDLE out)
{
    wb_object *o = wb_obj_new(WB_OBJ_KEY);
    if (!o) return STATUS_NO_MEMORY;
    o->u.key.key = k;
    k->refs++;
    HANDLE h;
    NTSTATUS st = wb_handle_alloc(o, &h);
    pthread_mutex_unlock(&reg_lock);   /* release may need the lock */
    wb_obj_release(o);
    pthread_mutex_lock(&reg_lock);
    if (NT_SUCCESS(st)) *out = h;
    return st;
}

/* Walk ObjectAttributes to a key. Returns the parent and the final name
 * when `want_last` (for creation). Lock held. */
static NTSTATUS walk(const OBJECT_ATTRIBUTES *oa, rkey **found, rkey **parent, const WCHAR **last, size_t *last_len)
{
    if (!oa || !oa->ObjectName) return STATUS_OBJECT_NAME_INVALID;
    const WCHAR *p = oa->ObjectName->Buffer;
    size_t n = oa->ObjectName->Length / 2;
    rkey *k = NULL;
    if (oa->RootDirectory) {
        NTSTATUS st = key_from_handle(oa->RootDirectory, &k);
        if (!NT_SUCCESS(st)) return st;
    } else {
        static const WCHAR prefix[] = u"\\REGISTRY";
        if (n < 9 || name_cmp(p, 9, prefix, 9) || (n > 9 && p[9] != '\\')) return STATUS_OBJECT_PATH_NOT_FOUND;
        k = root;
        p += 9;
        n -= 9;
    }
    while (n && *p == '\\') { p++; n--; }
    while (n && p[n - 1] == '\\') n--;

    *found = NULL;
    if (parent) *parent = NULL;
    while (n) {
        size_t c = 0;
        while (c < n && p[c] != '\\') c++;
        if (c > 255) return STATUS_INVALID_PARAMETER;
        int is_last = c == n;
        rkey *s = find_sub(k, p, c, NULL);
        if (!s) {
            if (is_last && parent) { *parent = k; *last = p; *last_len = c; return STATUS_OBJECT_NAME_NOT_FOUND; }
            return is_last ? STATUS_OBJECT_NAME_NOT_FOUND : STATUS_OBJECT_PATH_NOT_FOUND;
        }
        k = s;
        p += c;
        n -= c;
        while (n && *p == '\\') { p++; n--; }
    }
    *found = k;
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------------ */
/* services                                                            */

NTSTATUS wbr_NtCreateKey(PHANDLE KeyHandle, ACCESS_MASK DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes,
                        ULONG TitleIndex, PUNICODE_STRING Class, ULONG CreateOptions, PULONG Disposition)
{
    (void)DesiredAccess; (void)TitleIndex;
    if (!KeyHandle) return STATUS_ACCESS_VIOLATION;
    pthread_mutex_lock(&reg_lock);
    ensure_loaded();
    rkey *k = NULL, *parent = NULL;
    const WCHAR *last = NULL;
    size_t last_len = 0;
    NTSTATUS st = walk(ObjectAttributes, &k, &parent, &last, &last_len);
    ULONG disp = REG_OPENED_EXISTING_KEY;
    if (st == STATUS_OBJECT_NAME_NOT_FOUND && parent) {
        if (parent == root || parent == root->subs[1] /* \REGISTRY\USER */) st = STATUS_ACCESS_DENIED;
        else if ((CreateOptions & REG_OPTION_VOLATILE) == 0 && parent->volatile_) st = STATUS_CANNOT_DELETE;   /* CHILD_MUST_BE_VOLATILE */
        else if (!(k = add_sub(parent, last, last_len, CreateOptions & REG_OPTION_VOLATILE))) st = STATUS_NO_MEMORY;
        else {
            disp = REG_CREATED_NEW_KEY;
            if (Class && Class->Length) { k->cls = wdup(Class->Buffer, Class->Length / 2); k->clen = Class->Length / 2; }
            touch(parent);
            st = STATUS_SUCCESS;
        }
    }
    if (NT_SUCCESS(st)) st = publish(k, KeyHandle);
    pthread_mutex_unlock(&reg_lock);
    if (NT_SUCCESS(st) && Disposition) *Disposition = disp;
    return st;
}

NTSTATUS wbr_NtOpenKeyEx(PHANDLE KeyHandle, ACCESS_MASK DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes, ULONG OpenOptions)
{
    (void)DesiredAccess; (void)OpenOptions;
    if (!KeyHandle) return STATUS_ACCESS_VIOLATION;
    pthread_mutex_lock(&reg_lock);
    ensure_loaded();
    rkey *k = NULL;
    NTSTATUS st = walk(ObjectAttributes, &k, NULL, NULL, NULL);
    if (NT_SUCCESS(st)) st = publish(k, KeyHandle);
    pthread_mutex_unlock(&reg_lock);
    return st;
}

NTSTATUS wbr_NtOpenKey(PHANDLE KeyHandle, ACCESS_MASK DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes)
{
    return wbr_NtOpenKeyEx(KeyHandle, DesiredAccess, ObjectAttributes, 0);
}

NTSTATUS wbr_NtDeleteKey(HANDLE KeyHandle)
{
    pthread_mutex_lock(&reg_lock);
    rkey *k = NULL;
    NTSTATUS st = key_from_handle(KeyHandle, &k);
    if (NT_SUCCESS(st)) {
        if (k->nsubs || !k->parent || k->hive < 0 || k == hive_root[k->hive]) st = STATUS_CANNOT_DELETE;
        else {
            rkey *p = k->parent;
            size_t pos;
            if (find_sub(p, k->name, k->nlen, &pos) == k) {
                memmove(p->subs + pos, p->subs + pos + 1, (p->nsubs - pos - 1) * sizeof *p->subs);
                p->nsubs--;
            }
            touch(p);
            k->deleted = 1;                         /* freed when the last handle closes */
        }
    }
    pthread_mutex_unlock(&reg_lock);
    return st;
}

NTSTATUS wbr_NtSetValueKey(HANDLE KeyHandle, PUNICODE_STRING ValueName, ULONG TitleIndex, ULONG Type,
                          PVOID Data, ULONG DataSize)
{
    (void)TitleIndex;
    if (DataSize && !Data) return STATUS_ACCESS_VIOLATION;
    size_t n = ValueName ? ValueName->Length / 2 : 0;
    if (n > 16383) return STATUS_INVALID_PARAMETER;
    pthread_mutex_lock(&reg_lock);
    rkey *k = NULL;
    NTSTATUS st = key_from_handle(KeyHandle, &k);
    if (NT_SUCCESS(st) && set_val(k, n ? ValueName->Buffer : NULL, n, Type, Data, DataSize) < 0) st = STATUS_NO_MEMORY;
    pthread_mutex_unlock(&reg_lock);
    return st;
}

NTSTATUS wbr_NtDeleteValueKey(HANDLE KeyHandle, PUNICODE_STRING ValueName)
{
    size_t n = ValueName ? ValueName->Length / 2 : 0;
    pthread_mutex_lock(&reg_lock);
    rkey *k = NULL;
    NTSTATUS st = key_from_handle(KeyHandle, &k);
    if (NT_SUCCESS(st)) {
        rvalue *v = find_val(k, n ? ValueName->Buffer : NULL, n);
        if (!v) st = STATUS_OBJECT_NAME_NOT_FOUND;
        else {
            free(v->name);
            free(v->data);
            size_t i = (size_t)(v - k->vals);
            memmove(k->vals + i, k->vals + i + 1, (k->nvals - i - 1) * sizeof *k->vals);
            k->nvals--;
            touch(k);
        }
    }
    pthread_mutex_unlock(&reg_lock);
    return st;
}

/* write header+tail with NT partial semantics */
static NTSTATUS emit(void *out, ULONG len, PULONG result, const void *hdr, ULONG hlen,
                     const void *a, ULONG alen, ULONG b_off, const void *b, ULONG blen)
{
    ULONG need = b ? b_off + blen : hlen + alen;
    if (result) *result = need;
    if (len < hlen) return STATUS_BUFFER_TOO_SMALL;
    memcpy(out, hdr, hlen);
    ULONG room = len - hlen;
    memcpy((uint8_t *)out + hlen, a, alen < room ? alen : room);
    if (b && len > b_off) memcpy((uint8_t *)out + b_off, b, blen < len - b_off ? blen : len - b_off);
    return len < need ? STATUS_BUFFER_OVERFLOW : STATUS_SUCCESS;
}

static NTSTATUS value_info(const rvalue *v, ULONG cls, PVOID out, ULONG len, PULONG result)
{
    ULONG nbytes = v->nlen * 2u;
    switch (cls) {
    case KeyValueBasicInformation: {
        ULONG h[3] = { 0, v->type, nbytes };
        return emit(out, len, result, h, 12, v->name, nbytes, 0, NULL, 0);
    }
    case KeyValuePartialInformation: {
        ULONG h[3] = { 0, v->type, v->size };
        return emit(out, len, result, h, 12, v->data, v->size, 0, NULL, 0);
    }
    case KeyValueFullInformation: {
        ULONG off = (20 + nbytes + 7) & ~7u;
        ULONG h[5] = { 0, v->type, off, v->size, nbytes };
        return emit(out, len, result, h, 20, v->name, nbytes, off, v->data, v->size);
    }
    default:
        return STATUS_INVALID_PARAMETER;
    }
}

NTSTATUS wbr_NtQueryValueKey(HANDLE KeyHandle, PUNICODE_STRING ValueName, ULONG KeyValueInformationClass,
                            PVOID KeyValueInformation, ULONG Length, PULONG ResultLength)
{
    size_t n = ValueName ? ValueName->Length / 2 : 0;
    pthread_mutex_lock(&reg_lock);
    rkey *k = NULL;
    NTSTATUS st = key_from_handle(KeyHandle, &k);
    if (NT_SUCCESS(st)) {
        rvalue *v = find_val(k, n ? ValueName->Buffer : NULL, n);
        st = v ? value_info(v, KeyValueInformationClass, KeyValueInformation, Length, ResultLength)
               : STATUS_OBJECT_NAME_NOT_FOUND;
    }
    pthread_mutex_unlock(&reg_lock);
    return st;
}

NTSTATUS wbr_NtEnumerateValueKey(HANDLE KeyHandle, ULONG Index, ULONG KeyValueInformationClass,
                                PVOID KeyValueInformation, ULONG Length, PULONG ResultLength)
{
    pthread_mutex_lock(&reg_lock);
    rkey *k = NULL;
    NTSTATUS st = key_from_handle(KeyHandle, &k);
    if (NT_SUCCESS(st))
        st = Index < k->nvals ? value_info(&k->vals[Index], KeyValueInformationClass, KeyValueInformation, Length, ResultLength)
                              : STATUS_NO_MORE_ENTRIES;
    pthread_mutex_unlock(&reg_lock);
    return st;
}

static void full_name(const rkey *k, WCHAR *out, size_t cap, size_t *len)
{
    const rkey *chain[128];
    int n = 0;
    for (const rkey *p = k; p && n < 128; p = p->parent) chain[n++] = p;
    size_t o = 0;
    while (n--) {
        if (o + 1 < cap) out[o++] = '\\';
        for (size_t i = 0; i < chain[n]->nlen && o < cap; i++) out[o++] = chain[n]->name[i];
    }
    *len = o;
}

static NTSTATUS key_info(const rkey *k, ULONG cls, PVOID out, ULONG len, PULONG result)
{
    ULONG nbytes = k->nlen * 2u, cbytes = k->clen * 2u;
    switch (cls) {
    case KeyBasicInformation: {
        uint8_t h[16];
        memcpy(h, &k->modified, 8);
        ULONG t[2] = { 0, nbytes };
        memcpy(h + 8, t, 8);
        return emit(out, len, result, h, 16, k->name, nbytes, 0, NULL, 0);
    }
    case KeyNodeInformation: {
        uint8_t h[24];
        memcpy(h, &k->modified, 8);
        ULONG off = 24 + nbytes;
        ULONG t[4] = { 0, cbytes ? off : 0xFFFFFFFF, cbytes, nbytes };
        memcpy(h + 8, t, 16);
        return emit(out, len, result, h, 24, k->name, nbytes, off, k->cls, cbytes);
    }
    case KeyFullInformation: {
        ULONG maxn = 0, maxc = 0, maxvn = 0, maxvd = 0;
        for (size_t i = 0; i < k->nsubs; i++) {
            if (k->subs[i]->nlen * 2u > maxn) maxn = k->subs[i]->nlen * 2u;
            if (k->subs[i]->clen * 2u > maxc) maxc = k->subs[i]->clen * 2u;
        }
        for (size_t i = 0; i < k->nvals; i++) {
            if (k->vals[i].nlen * 2u > maxvn) maxvn = k->vals[i].nlen * 2u;
            if (k->vals[i].size > maxvd) maxvd = k->vals[i].size;
        }
        uint8_t h[44];
        memcpy(h, &k->modified, 8);
        ULONG t[9] = { 0, cbytes ? 44u : 0xFFFFFFFF, cbytes, (ULONG)k->nsubs, maxn, maxc, (ULONG)k->nvals, maxvn, maxvd };
        memcpy(h + 8, t, 36);
        return emit(out, len, result, h, 44, k->cls, cbytes, 0, NULL, 0);
    }
    case KeyNameInformation: {
        WCHAR name[4096];
        size_t n;
        full_name(k, name, 4096, &n);
        ULONG h = (ULONG)n * 2;
        return emit(out, len, result, &h, 4, name, h, 0, NULL, 0);
    }
    default:
        return STATUS_INVALID_PARAMETER;
    }
}

NTSTATUS wbr_NtQueryKey(HANDLE KeyHandle, ULONG KeyInformationClass, PVOID KeyInformation, ULONG Length, PULONG ResultLength)
{
    pthread_mutex_lock(&reg_lock);
    rkey *k = NULL;
    NTSTATUS st = key_from_handle(KeyHandle, &k);
    if (NT_SUCCESS(st)) st = key_info(k, KeyInformationClass, KeyInformation, Length, ResultLength);
    pthread_mutex_unlock(&reg_lock);
    return st;
}

NTSTATUS wbr_NtEnumerateKey(HANDLE KeyHandle, ULONG Index, ULONG KeyInformationClass, PVOID KeyInformation,
                           ULONG Length, PULONG ResultLength)
{
    pthread_mutex_lock(&reg_lock);
    rkey *k = NULL;
    NTSTATUS st = key_from_handle(KeyHandle, &k);
    if (NT_SUCCESS(st))
        st = Index < k->nsubs ? key_info(k->subs[Index], KeyInformationClass, KeyInformation, Length, ResultLength)
                              : STATUS_NO_MORE_ENTRIES;
    pthread_mutex_unlock(&reg_lock);
    return st;
}

NTSTATUS wbr_NtFlushKey(HANDLE KeyHandle)
{
    rkey *k = NULL;
    pthread_mutex_lock(&reg_lock);
    NTSTATUS st = key_from_handle(KeyHandle, &k);
    if (NT_SUCCESS(st) && k->hive >= 0 && hive_dirty[k->hive]) save_hive(k->hive);
    pthread_mutex_unlock(&reg_lock);
    return st;
}
