/* cmd.c - WinBridge's command interpreter (cmd.exe), a Windows program.
 *
 *   cmd /c <command line>      run and exit with ERRORLEVEL
 *   cmd /k <command line>      run, then stay interactive
 *   cmd                        interactive
 *
 * Supported: %VAR% %ERRORLEVEL% %CD% %0-%9 %* %~dp0 %~1 (and !VAR! after
 * setlocal enabledelayedexpansion); & && || | ( ) blocks spanning lines;
 * > >> < 2> 2>> 2>&1; builtins echo set (incl. /a /p) cd dir type copy del
 * md rd ren move cls exit rem goto call shift pause setlocal endlocal ver
 * title pushd popd if for (lists, wildcards, /l) start; external programs via
 * PATH/PATHEXT, batch files in-process.
 * Not yet: for /f, delayed expansion inside for bodies per iteration,
 * escape character ^ beyond a single next char, assoc.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define __USE_MINGW_ANSI_STDIO 0
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <shellapi.h>

#define LINE_MAX_ 8192

typedef struct { HANDLE in, out, err; } io_t;

typedef struct batch {
    char  **lines;
    int     nlines, pc;
    char   *args[64];
    int     nargs, shift;
    char    path[MAX_PATH];
    int     is_call_label;
    struct batch *parent;
} batch_t;

static int errorlevel;
static int echo_on = 1;
static int delayed;
static batch_t *cur;
static int exit_batch, exit_process, exit_code;

/* ---------------- output ---------------- */

static void out_n(HANDLE h, const char *s, size_t n)
{
    DWORD w;
    if (n) WriteFile(h, s, (DWORD)n, &w, NULL);
}
static void out_s(HANDLE h, const char *s) { out_n(h, s, strlen(s)); }
static void out_line(HANDLE h, const char *s) { out_s(h, s); out_s(h, "\r\n"); }

static void out_fmt(HANDLE h, const char *fmt, ...)
{
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n > 0) out_n(h, buf, (size_t)(n < (int)sizeof buf ? n : (int)sizeof buf - 1));
}

/* ---------------- small string helpers ---------------- */

static char *skip_ws(char *p) { while (*p == ' ' || *p == '\t') p++; return p; }

static void rtrim(char *s)
{
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n')) s[--n] = 0;
}

static int word_is(const char *p, const char *w)    /* case-insensitive word at p */
{
    size_t n = strlen(w);
    return !_strnicmp(p, w, n) && (!p[n] || strchr(" \t,;=(/.:\"\r\n", p[n]));
}

static void unquote(char *s)
{
    size_t n = strlen(s);
    if (n >= 2 && s[0] == '"' && s[n - 1] == '"') { memmove(s, s + 1, n - 2); s[n - 2] = 0; }
}

/* next token (quotes kept), returns pointer after it */
static char *next_token(char *p, char *tok, size_t cap)
{
    p = skip_ws(p);
    size_t o = 0;
    int q = 0;
    while (*p && (q || (*p != ' ' && *p != '\t'))) {
        if (*p == '"') q = !q;
        if (o + 1 < cap) tok[o++] = *p;
        p++;
    }
    tok[o] = 0;
    return p;
}

/* ---------------- environment ---------------- */

static int get_var(const char *name, char *out, size_t cap)
{
    if (!_stricmp(name, "ERRORLEVEL")) { snprintf(out, cap, "%d", errorlevel); return 1; }
    if (!_stricmp(name, "CD")) { GetCurrentDirectoryA((DWORD)cap, out); return 1; }
    DWORD n = GetEnvironmentVariableA(name, out, (DWORD)cap);
    return n > 0 && n < cap;
}

/* %...% expansion of one line (phase 1) */
static void expand(const char *in, char *out, size_t cap, int for_batch)
{
    size_t o = 0;
#define PUT(c) do { if (o + 1 < cap) out[o++] = (c); } while (0)
#define PUTS(s) do { for (const char *_s = (s); *_s; _s++) PUT(*_s); } while (0)
    for (const char *p = in; *p; p++) {
        if (*p != '%') { PUT(*p); continue; }
        if (p[1] == '%') { PUT('%'); p++; continue; }
        if (cur && for_batch) {
            if (p[1] == '*') {                        /* all arguments */
                for (int i = cur->shift + 1; i < cur->nargs; i++) { if (i > cur->shift + 1) PUT(' '); PUTS(cur->args[i]); }
                p++;
                continue;
            }
            if (p[1] >= '0' && p[1] <= '9') {
                int i = p[1] - '0' + cur->shift;
                if (p[1] == '0') i = 0;
                if (i < cur->nargs) PUTS(cur->args[i]);
                p++;
                continue;
            }
            if (p[1] == '~') {                        /* %~1, %~dp0, %~nx1, ... */
                const char *q = p + 2;
                char mods[8] = "";
                int m = 0;
                while (strchr("fdpnx", *q) && *q && m < 7) mods[m++] = *q++;
                if (*q >= '0' && *q <= '9') {
                    int i = *q - '0';
                    if (i) i += cur->shift;
                    char arg[MAX_PATH] = "";
                    if (i < cur->nargs) { snprintf(arg, sizeof arg, "%s", cur->args[i]); unquote(arg); }
                    if (i == 0) snprintf(arg, sizeof arg, "%s", cur->path);
                    if (!m) PUTS(arg);
                    else {
                        char full[MAX_PATH], *fname = NULL;
                        if (!GetFullPathNameA(arg, MAX_PATH, full, &fname)) snprintf(full, sizeof full, "%s", arg);
                        if (!fname) fname = full + strlen(full);
                        char *dot = strrchr(fname, '.');
                        if (strchr(mods, 'f')) PUTS(full);
                        else {
                            if (strchr(mods, 'd') && full[1] == ':') { PUT(full[0]); PUT(':'); }
                            if (strchr(mods, 'p')) for (const char *c = full + 2; c < fname; c++) PUT(*c);
                            if (strchr(mods, 'n')) for (const char *c = fname; *c && c != dot; c++) PUT(*c);
                            if (strchr(mods, 'x') && dot) PUTS(dot);
                        }
                    }
                    p = q;
                    continue;
                }
            }
        }
        const char *e = strchr(p + 1, '%');
        if (e && e > p + 1) {
            char name[256], val[LINE_MAX_];
            size_t n = (size_t)(e - p - 1);
            if (n < sizeof name) {
                memcpy(name, p + 1, n);
                name[n] = 0;
                if (get_var(name, val, sizeof val)) { PUTS(val); p = e; continue; }
                if (for_batch) { p = e; continue; }   /* undefined in a batch: empty */
            }
        }
        PUT('%');
    }
    out[o] = 0;
#undef PUT
#undef PUTS
}

/* !VAR! expansion (setlocal enabledelayedexpansion) */
static void expand_delayed(char *s)
{
    if (!delayed || !strchr(s, '!')) return;
    char out[LINE_MAX_];
    size_t o = 0;
    for (char *p = s; *p && o + 1 < sizeof out; p++) {
        char *e = *p == '!' ? strchr(p + 1, '!') : NULL;
        if (e && e > p + 1) {
            char name[256], val[LINE_MAX_];
            size_t n = (size_t)(e - p - 1);
            if (n < sizeof name) {
                memcpy(name, p + 1, n);
                name[n] = 0;
                if (get_var(name, val, sizeof val)) for (char *v = val; *v && o + 1 < sizeof out; v++) out[o++] = *v;
                p = e;
                continue;
            }
        }
        out[o++] = *p;
    }
    out[o] = 0;
    strcpy(s, out);
}

/* ---------------- forward declarations ---------------- */

static void run_seq(char *s, io_t io);
static int run_batch(const char *path, char *args, io_t io, int is_call, const char *label);

/* ---------------- builtins ---------------- */

static void print_error(io_t io, const char *msg) { out_line(io.err, msg); }

static int bi_echo(char *args, io_t io)
{
    /* the character right after ECHO is a separator; "echo." / "echo:" print an empty line */
    if (!*args) { out_line(io.out, echo_on ? "ECHO is on." : "ECHO is off."); return 0; }
    char *text = args + 1;
    char t2[16];
    snprintf(t2, sizeof t2, "%.15s", skip_ws(args));
    rtrim(t2);
    if (args[0] == ' ' || args[0] == '\t') {
        if (!_stricmp(t2, "off")) { echo_on = 0; return 0; }
        if (!_stricmp(t2, "on")) { echo_on = 1; return 0; }
        if (!*skip_ws(args)) { out_line(io.out, echo_on ? "ECHO is on." : "ECHO is off."); return 0; }
    }
    out_line(io.out, text);
    return 0;
}

/* ---- set /a: + - * / % ( ) unary -, variables, = += -= *= /= ---- */
typedef struct { const char *p; int err; } expr_t;
static long long ex_assign(expr_t *e);

static void ex_ws(expr_t *e) { while (*e->p == ' ' || *e->p == '\t') e->p++; }

static long long ex_atom(expr_t *e)
{
    ex_ws(e);
    if (*e->p == '(') { e->p++; long long v = ex_assign(e); ex_ws(e); if (*e->p == ')') e->p++; else e->err = 1; return v; }
    if (*e->p == '-') { e->p++; return -ex_atom(e); }
    if (*e->p == '+') { e->p++; return ex_atom(e); }
    if (isdigit((unsigned char)*e->p)) return strtoll(e->p, (char **)&e->p, 0);
    if (isalpha((unsigned char)*e->p) || *e->p == '_') {
        char name[128];
        int n = 0;
        while ((isalnum((unsigned char)*e->p) || *e->p == '_') && n < 127) name[n++] = *e->p++;
        name[n] = 0;
        char val[64];
        return get_var(name, val, sizeof val) ? strtoll(val, NULL, 0) : 0;
    }
    e->err = 1;
    return 0;
}

static long long ex_mul(expr_t *e)
{
    long long v = ex_atom(e);
    for (;;) {
        ex_ws(e);
        char op = *e->p;
        if ((op != '*' && op != '/' && op != '%') || e->p[1] == '=') return v;
        e->p++;
        long long r = ex_atom(e);
        if ((op == '/' || op == '%') && !r) { e->err = 2; return 0; }
        v = op == '*' ? v * r : op == '/' ? v / r : v % r;
    }
}

static long long ex_add(expr_t *e)
{
    long long v = ex_mul(e);
    for (;;) {
        ex_ws(e);
        char op = *e->p;
        if ((op != '+' && op != '-') || e->p[1] == '=') return v;
        e->p++;
        long long r = ex_mul(e);
        v = op == '+' ? v + r : v - r;
    }
}

static long long ex_assign(expr_t *e)
{
    ex_ws(e);
    const char *save = e->p;
    char name[128];
    int n = 0;
    while ((isalnum((unsigned char)*e->p) || *e->p == '_') && n < 127) name[n++] = *e->p++;
    name[n] = 0;
    ex_ws(e);
    char op = 0;
    if (n && !isdigit((unsigned char)name[0])) {
        if (*e->p == '=' && e->p[1] != '=') { op = '='; e->p++; }
        else if (strchr("+-*/%", *e->p) && *e->p && e->p[1] == '=') { op = *e->p; e->p += 2; }
    }
    if (!op) { e->p = save; return ex_add(e); }
    long long r = ex_assign(e), v = r;
    if (op != '=') {
        char cur_v[64];
        long long c = get_var(name, cur_v, sizeof cur_v) ? strtoll(cur_v, NULL, 0) : 0;
        if ((op == '/' || op == '%') && !r) { e->err = 2; return 0; }
        v = op == '+' ? c + r : op == '-' ? c - r : op == '*' ? c * r : op == '/' ? c / r : c % r;
    }
    char buf[32];
    snprintf(buf, sizeof buf, "%lld", v);
    SetEnvironmentVariableA(name, buf);
    return v;
}

static int bi_set(char *args, io_t io)
{
    args = skip_ws(args);
    if (!_strnicmp(args, "/a", 2)) {
        char expr[LINE_MAX_];
        snprintf(expr, sizeof expr, "%s", skip_ws(args + 2));
        unquote(expr);
        long long last = 0;
        expr_t e = { expr, 0 };
        for (;;) {                                    /* comma-separated expressions */
            last = ex_assign(&e);
            ex_ws(&e);
            if (*e.p != ',') break;
            e.p++;
        }
        if (e.err || *e.p) {
            print_error(io, e.err == 2 ? "Divide by zero error." : "Missing operand.");
            return 1;
        }
        if (!cur) out_fmt(io.out, "%lld\r\n", last);   /* interactive / cmd /c prints the result */
        return 0;
    }
    if (!_strnicmp(args, "/p", 2)) {
        char *def = skip_ws(args + 2);
        char *eq = strchr(def, '=');
        if (!eq) return 1;
        *eq = 0;
        out_s(io.out, eq + 1);
        char line[1024];
        DWORD n = 0, got;
        char c;
        while (n < sizeof line - 1 && ReadFile(io.in, &c, 1, &got, NULL) && got && c != '\n') if (c != '\r') line[n++] = c;
        line[n] = 0;
        if (!n) return 1;
        SetEnvironmentVariableA(def, line);
        return 0;
    }
    char def[LINE_MAX_];
    snprintf(def, sizeof def, "%s", args);
    if (def[0] == '"') {                              /* set "NAME=value" */
        char *endq = strrchr(def, '"');
        if (endq > def) *endq = 0;
        memmove(def, def + 1, strlen(def));
    } else {
        rtrim(def);
    }
    char *eq = strchr(def, '=');
    if (!eq) {                                        /* list variables (with prefix) */
        char *blk = GetEnvironmentStringsA();
        int any = 0;
        size_t plen = strlen(def);
        for (char *p = blk; *p; p += strlen(p) + 1) {
            if (*p == '=') continue;
            if (!plen || !_strnicmp(p, def, plen)) { out_line(io.out, p); any = 1; }
        }
        FreeEnvironmentStringsA(blk);
        if (!any && plen) { out_fmt(io.err, "Environment variable %s not defined\r\n", def); return 1; }
        return 0;
    }
    *eq = 0;
    if (!*def) { print_error(io, "The syntax of the command is incorrect."); return 1; }
    SetEnvironmentVariableA(def, eq[1] ? eq + 1 : NULL);
    return 0;
}

static int bi_cd(char *args, io_t io)
{
    char path[MAX_PATH];
    args = skip_ws(args);
    if (!_strnicmp(args, "/d", 2)) args = skip_ws(args + 2);
    snprintf(path, sizeof path, "%s", args);
    rtrim(path);
    unquote(path);
    if (!*path) {
        char cwd[MAX_PATH];
        GetCurrentDirectoryA(sizeof cwd, cwd);
        out_line(io.out, cwd);
        return 0;
    }
    if (!SetCurrentDirectoryA(path)) { print_error(io, "The system cannot find the path specified."); return 1; }
    return 0;
}

static int bi_dir(char *args, io_t io)
{
    int bare = 0;
    char target[MAX_PATH] = "", tok[MAX_PATH];
    char *p = args;
    while (*(p = skip_ws(p))) {
        p = next_token(p, tok, sizeof tok);
        if (!_stricmp(tok, "/b")) bare = 1;
        else if (tok[0] != '/') { snprintf(target, sizeof target, "%s", tok); unquote(target); }
    }
    char pattern[MAX_PATH + 4];
    if (!*target) snprintf(pattern, sizeof pattern, "*");
    else {
        DWORD a = GetFileAttributesA(target);
        if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) snprintf(pattern, sizeof pattern, "%s\\*", target);
        else snprintf(pattern, sizeof pattern, "%s", target);
    }
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA(pattern, &fd);
    if (f == INVALID_HANDLE_VALUE) { print_error(io, "File Not Found"); return 1; }
    if (!bare) {
        char full[MAX_PATH];
        GetFullPathNameA(pattern, sizeof full, full, NULL);
        char *s = strrchr(full, '\\');
        if (s) *s = 0;
        out_fmt(io.out, "\r\n Directory of %s\r\n\r\n", full);
    }
    int files = 0, dirs = 0;
    long long bytes = 0;
    do {
        int isdir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (bare) {
            if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
            out_line(io.out, fd.cFileName);
        } else {
            long long size = ((long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            if (isdir) out_fmt(io.out, "    <DIR>          %s\r\n", fd.cFileName);
            else out_fmt(io.out, "    %14lld %s\r\n", size, fd.cFileName);
            if (isdir) dirs++; else { files++; bytes += size; }
        }
    } while (FindNextFileA(f, &fd));
    FindClose(f);
    if (!bare) out_fmt(io.out, "%16d File(s) %14lld bytes\r\n%16d Dir(s)\r\n", files, bytes, dirs);
    return 0;
}

static int bi_type(char *args, io_t io)
{
    char tok[MAX_PATH];
    char *p = args;
    int rc = 0;
    while (*(p = skip_ws(p))) {
        p = next_token(p, tok, sizeof tok);
        unquote(tok);
        HANDLE h = CreateFileA(tok, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) { print_error(io, "The system cannot find the file specified."); rc = 1; continue; }
        char buf[4096];
        DWORD got;
        while (ReadFile(h, buf, sizeof buf, &got, NULL) && got) out_n(io.out, buf, got);
        CloseHandle(h);
    }
    return rc;
}

/* collect files matching a pattern; returns count, fills full paths */
static int expand_files(const char *pattern, char names[][MAX_PATH], int max)
{
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA(pattern, &fd);
    if (f == INVALID_HANDLE_VALUE) return 0;
    char dir[MAX_PATH];
    snprintf(dir, sizeof dir, "%s", pattern);
    char *s = strrchr(dir, '\\');
    if (s) s[1] = 0; else dir[0] = 0;
    int n = 0;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (n < max) snprintf(names[n++], MAX_PATH, "%s%s", dir, fd.cFileName);
    } while (FindNextFileA(f, &fd));
    FindClose(f);
    return n;
}

static int bi_copy_move(char *args, io_t io, int move)
{
    char src[MAX_PATH] = "", dst[MAX_PATH] = "", tok[MAX_PATH];
    char *p = args;
    while (*(p = skip_ws(p))) {
        p = next_token(p, tok, sizeof tok);
        if (tok[0] == '/') continue;                  /* /y /b ... */
        unquote(tok);
        if (!*src) snprintf(src, sizeof src, "%s", tok); else snprintf(dst, sizeof dst, "%s", tok);
    }
    if (!*src) { print_error(io, "The syntax of the command is incorrect."); return 1; }
    if (!*dst) snprintf(dst, sizeof dst, ".");
    static char list[64][MAX_PATH];
    int n = expand_files(src, list, 64);
    if (!n) { print_error(io, "The system cannot find the file specified."); return 1; }
    DWORD da = GetFileAttributesA(dst);
    int dst_dir = da != INVALID_FILE_ATTRIBUTES && (da & FILE_ATTRIBUTE_DIRECTORY);
    int done = 0;
    for (int i = 0; i < n; i++) {
        char target[MAX_PATH * 2];
        const char *base = strrchr(list[i], '\\');
        base = base ? base + 1 : list[i];
        if (dst_dir) snprintf(target, sizeof target, "%s\\%s", dst, base); else snprintf(target, sizeof target, "%s", dst);
        BOOL ok = move ? MoveFileExA(list[i], target, MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED)
                       : CopyFileA(list[i], target, FALSE);
        if (ok) done++;
    }
    out_fmt(io.out, "        %d file(s) %s.\r\n", done, move ? "moved" : "copied");
    return done == n ? 0 : 1;
}

static int bi_del(char *args, io_t io)
{
    char tok[MAX_PATH];
    char *p = args;
    int rc = 0;
    while (*(p = skip_ws(p))) {
        p = next_token(p, tok, sizeof tok);
        if (tok[0] == '/') continue;                  /* /q /f /s */
        unquote(tok);
        static char list[256][MAX_PATH];
        int n = expand_files(tok, list, 256);
        if (!n) { out_fmt(io.err, "Could Not Find %s\r\n", tok); rc = 1; continue; }
        for (int i = 0; i < n; i++) { SetFileAttributesA(list[i], FILE_ATTRIBUTE_NORMAL); DeleteFileA(list[i]); }
    }
    return rc;
}

static int make_dirs(const char *path)
{
    char tmp[MAX_PATH];
    snprintf(tmp, sizeof tmp, "%s", path);
    for (char *s = tmp + 1; *s; s++) {
        if (*s != '\\' && *s != '/') continue;
        if (s[-1] == ':') continue;
        char c = *s;
        *s = 0;
        CreateDirectoryA(tmp, NULL);
        *s = c;
    }
    return CreateDirectoryA(tmp, NULL) || GetLastError() == ERROR_ALREADY_EXISTS;
}

static int bi_md(char *args, io_t io)
{
    char tok[MAX_PATH];
    char *p = args;
    int rc = 0;
    while (*(p = skip_ws(p))) {
        p = next_token(p, tok, sizeof tok);
        unquote(tok);
        if (GetFileAttributesA(tok) != INVALID_FILE_ATTRIBUTES) {
            out_fmt(io.err, "A subdirectory or file %s already exists.\r\n", tok);
            rc = 1;
        } else if (!make_dirs(tok)) {
            print_error(io, "The system cannot find the path specified.");
            rc = 1;
        }
    }
    return rc;
}

static void remove_tree(const char *dir)
{
    char pat[MAX_PATH + 4], path[MAX_PATH * 2];
    snprintf(pat, sizeof pat, "%s\\*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA(pat, &fd);
    if (f != INVALID_HANDLE_VALUE) {
        do {
            if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
            snprintf(path, sizeof path, "%s\\%s", dir, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) remove_tree(path);
            else { SetFileAttributesA(path, FILE_ATTRIBUTE_NORMAL); DeleteFileA(path); }
        } while (FindNextFileA(f, &fd));
        FindClose(f);
    }
    RemoveDirectoryA(dir);
}

static int bi_rd(char *args, io_t io)
{
    char tok[MAX_PATH];
    char *p = args;
    int recursive = 0, rc = 0;
    while (*(p = skip_ws(p))) {
        p = next_token(p, tok, sizeof tok);
        if (!_stricmp(tok, "/s")) { recursive = 1; continue; }
        if (tok[0] == '/') continue;
        unquote(tok);
        if (recursive) {
            if (GetFileAttributesA(tok) == INVALID_FILE_ATTRIBUTES) { print_error(io, "The system cannot find the file specified."); rc = 1; }
            else remove_tree(tok);
        } else if (!RemoveDirectoryA(tok)) {
            print_error(io, GetLastError() == ERROR_DIR_NOT_EMPTY ? "The directory is not empty." : "The system cannot find the file specified.");
            rc = 1;
        }
    }
    return rc;
}

static int bi_ren(char *args, io_t io)
{
    char src[MAX_PATH], name[MAX_PATH], target[MAX_PATH * 2];
    char *p = next_token(args, src, sizeof src);
    next_token(p, name, sizeof name);
    unquote(src);
    unquote(name);
    if (!*src || !*name) { print_error(io, "The syntax of the command is incorrect."); return 1; }
    const char *s = strrchr(src, '\\');
    snprintf(target, sizeof target, "%.*s%s", s ? (int)(s - src + 1) : 0, src, name);
    if (!MoveFileA(src, target)) {
        print_error(io, GetLastError() == ERROR_ALREADY_EXISTS ? "A duplicate file name exists, or the file\r\ncannot be found." : "The system cannot find the file specified.");
        return 1;
    }
    return 0;
}

/* ---- setlocal / endlocal ---- */
typedef struct local { char *env; char cwd[MAX_PATH]; int delayed; struct local *next; } local_t;
static local_t *locals;

static void bi_setlocal(char *args)
{
    local_t *l = calloc(1, sizeof *l);
    char *blk = GetEnvironmentStringsA();
    size_t n = 0;
    for (char *p = blk; *p; p += strlen(p) + 1) n = (size_t)(p - blk) + strlen(p) + 1;
    l->env = malloc(n + 1);
    memcpy(l->env, blk, n);
    l->env[n] = 0;
    FreeEnvironmentStringsA(blk);
    GetCurrentDirectoryA(MAX_PATH, l->cwd);
    l->delayed = delayed;
    l->next = locals;
    locals = l;
    if (strstr(args, "enabledelayedexpansion") || strstr(args, "EnableDelayedExpansion")) delayed = 1;
    if (strstr(args, "disabledelayedexpansion") || strstr(args, "DisableDelayedExpansion")) delayed = 0;
}

static void bi_endlocal(void)
{
    local_t *l = locals;
    if (!l) return;
    locals = l->next;
    char *blk = GetEnvironmentStringsA();             /* clear everything set since setlocal */
    for (char *p = blk; *p; p += strlen(p) + 1) {
        if (*p == '=') continue;
        char name[256];
        const char *eq = strchr(p, '=');
        size_t n = eq ? (size_t)(eq - p) : strlen(p);
        if (n >= sizeof name) continue;
        memcpy(name, p, n);
        name[n] = 0;
        SetEnvironmentVariableA(name, NULL);
    }
    FreeEnvironmentStringsA(blk);
    for (char *p = l->env; *p; p += strlen(p) + 1) {
        if (*p == '=') continue;
        char *eq = strchr(p, '=');
        if (!eq) continue;
        *eq = 0;
        SetEnvironmentVariableA(p, eq + 1);
        *eq = '=';
    }
    SetCurrentDirectoryA(l->cwd);
    delayed = l->delayed;
    free(l->env);
    free(l);
}

/* ---- pushd / popd ---- */
static char dir_stack[32][MAX_PATH];
static int dir_sp;

/* ---------------- external programs ---------------- */

static int find_program(const char *name, char *out)
{
    char exts[256];
    if (!GetEnvironmentVariableA("PATHEXT", exts, sizeof exts)) strcpy(exts, ".COM;.EXE;.BAT;.CMD");
    const char *base = strrchr(name, '\\');
    int has_ext = strchr(base ? base : name, '.') != NULL;
    char cwd_first[MAX_PATH * 2];
    GetCurrentDirectoryA(MAX_PATH, cwd_first);
    char path[8192];
    size_t cl = strlen(cwd_first);
    snprintf(path, sizeof path, "%s;", cwd_first);
    GetEnvironmentVariableA("PATH", path + cl + 1, (DWORD)(sizeof path - cl - 1));
    if (has_ext && SearchPathA(path, name, NULL, MAX_PATH, out, NULL)) return 1;
    for (char *e = strtok(exts, ";"); e; e = strtok(NULL, ";"))
        if (SearchPathA(path, name, e, MAX_PATH, out, NULL)) {
            char *dot = strrchr(out, '.');
            if (dot && !_stricmp(dot, e)) return 1;
        }
    return 0;
}

static int is_batch(const char *path)
{
    const char *dot = strrchr(path, '.');
    return dot && (!_stricmp(dot, ".bat") || !_stricmp(dot, ".cmd"));
}

/* start a program; wait = 0 returns the process handle in *proc */
static int run_external(char *line, io_t io, int wait, HANDLE *proc)
{
    char prog[MAX_PATH], full[MAX_PATH];
    char *rest = next_token(line, prog, sizeof prog);
    unquote(prog);
    if (!find_program(prog, full)) {
        out_fmt(io.err, "'%s' is not recognized as an internal or external command,\r\noperable program or batch file.\r\n", prog);
        return 9009;
    }
    if (is_batch(full)) return run_batch(full, rest, io, 0, NULL);

    STARTUPINFOA si;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = io.in;
    si.hStdOutput = io.out;
    si.hStdError = io.err;
    PROCESS_INFORMATION pi;
    char cmdline[LINE_MAX_];
    snprintf(cmdline, sizeof cmdline, "\"%s\"%s", full, rest);
    if (!CreateProcessA(full, cmdline, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) {
        out_fmt(io.err, "'%s' could not be started.\r\n", prog);
        return 9009;
    }
    CloseHandle(pi.hThread);
    if (!wait) { *proc = pi.hProcess; return 0; }
    DWORD code = 0;
    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    return (int)code;
}

/* ---------------- parsing ---------------- */

/* find the end of one element at depth 0: stops at & | && || or ')' */
static char *scan(char *p, char *stop_set_end)
{
    (void)stop_set_end;
    int q = 0, depth = 0;
    for (; *p; p++) {
        if (*p == '^' && p[1] && !q) { p++; continue; }
        if (*p == '"') q = !q;
        if (q) continue;
        if (*p == '(') depth++;
        else if (*p == ')') { if (!depth) return p; depth--; }
        else if (!depth && (*p == '&' || *p == '|' || *p == '\n')) return p;
    }
    return p;
}

/* extract redirections from a simple command (in place); returns 0 on error */
static int apply_redirs(char *cmd, io_t *io, HANDLE opened[3])
{
    char out[LINE_MAX_];
    size_t o = 0;
    int q = 0;
    for (char *p = cmd; *p; ) {
        if (*p == '"') q = !q;
        int fd = -1;
        if (!q && (*p == '>' || *p == '<')) fd = *p == '<' ? 0 : 1;
        else if (!q && (*p == '1' || *p == '2') && p[1] == '>' && (p == cmd || p[-1] == ' ')) { fd = *p - '0'; p++; }
        if (fd < 0) { out[o++] = *p++; continue; }
        int append = 0;
        if (*p == '>' && p[1] == '>') { append = 1; p++; }
        p++;
        if (*p == '&' && (p[1] == '1' || p[1] == '2')) {  /* 2>&1 */
            HANDLE src = p[1] == '1' ? io->out : io->err;
            if (fd == 1) io->out = src; else if (fd == 2) io->err = src;
            p += 2;
            continue;
        }
        char name[MAX_PATH];
        p = next_token(p, name, sizeof name);
        unquote(name);
        HANDLE h;
        if (fd == 0) h = CreateFileA(name, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        else {
            h = CreateFileA(name, GENERIC_WRITE, FILE_SHARE_READ, NULL, append ? OPEN_ALWAYS : CREATE_ALWAYS, 0, NULL);
            if (h != INVALID_HANDLE_VALUE && append) SetFilePointer(h, 0, NULL, FILE_END);
        }
        if (h == INVALID_HANDLE_VALUE) {
            print_error(*io, fd == 0 ? "The system cannot find the file specified." : "The system cannot find the path specified.");
            return 0;
        }
        if (opened[fd]) CloseHandle(opened[fd]);
        opened[fd] = h;
        if (fd == 0) io->in = h; else if (fd == 1) io->out = h; else io->err = h;
    }
    out[o] = 0;
    strcpy(cmd, out);
    return 1;
}

static int run_simple(char *cmd, io_t io, int wait, HANDLE *proc);

/* ---- IF ---- */
static int eval_if(char **pp, int *ok)
{
    char *p = skip_ws(*pp);
    int icase = 0, neg = 0;
    if (word_is(p, "/i")) { icase = 1; p = skip_ws(p + 2); }
    if (word_is(p, "not")) { neg = 1; p = skip_ws(p + 3); }
    char a[LINE_MAX_], b[LINE_MAX_], op[16];
    int r;
    if (word_is(p, "errorlevel")) {
        p = next_token(p + 10, a, sizeof a);
        r = errorlevel >= atoi(a);
    } else if (word_is(p, "exist")) {
        p = next_token(p + 5, a, sizeof a);
        unquote(a);
        if (strchr(a, '*') || strchr(a, '?')) {
            WIN32_FIND_DATAA fd;
            HANDLE f = FindFirstFileA(a, &fd);
            r = f != INVALID_HANDLE_VALUE;
            if (r) FindClose(f);
        } else {
            r = GetFileAttributesA(a) != INVALID_FILE_ATTRIBUTES;
        }
    } else if (word_is(p, "defined")) {
        p = next_token(p + 7, a, sizeof a);
        char v[16];
        r = GetEnvironmentVariableA(a, v, sizeof v) > 0;
    } else {
        /* s1==s2 or s1 OP s2 */
        char *eqeq = NULL;
        int q = 0;
        for (char *s = p; *s; s++) {
            if (*s == '"') q = !q;
            if (!q && s[0] == '=' && s[1] == '=') { eqeq = s; break; }
            if (!q && (*s == ' ' || *s == '\t')) break;
        }
        if (eqeq) {
            size_t n = (size_t)(eqeq - p);
            memcpy(a, p, n);
            a[n] = 0;
            p = next_token(eqeq + 2, b, sizeof b);
            r = icase ? !_stricmp(a, b) : !strcmp(a, b);
        } else {
            p = next_token(p, a, sizeof a);
            p = next_token(p, op, sizeof op);
            p = next_token(p, b, sizeof b);
            char *ea, *eb;
            long long x = strtoll(a, &ea, 0), y = strtoll(b, &eb, 0);
            int num = *a && *b && !*ea && !*eb;
            int c = num ? (x > y) - (x < y) : (icase ? _stricmp(a, b) : strcmp(a, b));
            if (!_stricmp(op, "EQU")) r = c == 0;
            else if (!_stricmp(op, "NEQ")) r = c != 0;
            else if (!_stricmp(op, "LSS")) r = c < 0;
            else if (!_stricmp(op, "LEQ")) r = c <= 0;
            else if (!_stricmp(op, "GTR")) r = c > 0;
            else if (!_stricmp(op, "GEQ")) r = c >= 0;
            else { *ok = 0; return 0; }
        }
    }
    *pp = p;
    *ok = 1;
    return neg ? !r : r;
}

/* the body after IF/FOR/ELSE: a ( block ) or the rest of the element */
static char *take_body(char *p, char *body, size_t cap, int *is_block)
{
    p = skip_ws(p);
    *is_block = *p == '(';
    char *e;
    if (*is_block) {
        int q = 0, depth = 0;
        for (e = p; *e; e++) {
            if (*e == '"') q = !q;
            if (q) continue;
            if (*e == '(') depth++;
            else if (*e == ')' && --depth == 0) break;
        }
        size_t n = (size_t)(e - p - 1);
        if (n >= cap) n = cap - 1;
        memcpy(body, p + 1, n);
        body[n] = 0;
        return *e ? e + 1 : e;
    }
    snprintf(body, cap, "%s", p);
    return p + strlen(p);
}

static void replace_var(const char *in, const char *var, const char *val, char *out, size_t cap)
{
    size_t vl = strlen(var), o = 0;
    for (const char *p = in; *p && o + 1 < cap; ) {
        if (!strncmp(p, var, vl)) { for (const char *v = val; *v && o + 1 < cap; v++) out[o++] = *v; p += vl; }
        else out[o++] = *p++;
    }
    out[o] = 0;
}

static int run_for(char *p, io_t io)
{
    p = skip_ws(p);
    int range = 0;
    if (word_is(p, "/l")) { range = 1; p = skip_ws(p + 2); }
    else if (word_is(p, "/f")) { print_error(io, "FOR /F is not supported yet."); return 1; }
    char var[8];
    p = next_token(p, var, sizeof var);
    p = skip_ws(p);
    if (!word_is(p, "in")) { print_error(io, "The syntax of the command is incorrect."); return 1; }
    p = skip_ws(p + 2);
    if (*p != '(') { print_error(io, "The syntax of the command is incorrect."); return 1; }
    char *close = strchr(p, ')');
    if (!close) return 1;
    char set[LINE_MAX_];
    size_t n = (size_t)(close - p - 1);
    memcpy(set, p + 1, n);
    set[n] = 0;
    p = skip_ws(close + 1);
    if (!word_is(p, "do")) { print_error(io, "The syntax of the command is incorrect."); return 1; }
    char body[LINE_MAX_];
    int blk;
    take_body(p + 2, body, sizeof body, &blk);

    char item[MAX_PATH * 2], line[LINE_MAX_];
    int rc = 0;
    if (range) {
        long long v[3] = { 0, 1, 0 };
        int k = 0;
        for (char *t = strtok(set, " ,;\t"); t && k < 3; t = strtok(NULL, " ,;\t")) v[k++] = strtoll(t, NULL, 0);
        for (long long i = v[0]; v[1] > 0 ? i <= v[2] : i >= v[2]; i += v[1]) {
            if (!v[1]) break;
            snprintf(item, sizeof item, "%lld", i);
            replace_var(body, var, item, line, sizeof line);
            run_seq(line, io);
            rc = errorlevel;
            if (exit_batch || exit_process) break;
        }
        return rc;
    }
    char *s = set;
    while (*(s = skip_ws(s))) {
        char tok[MAX_PATH];
        s = next_token(s, tok, sizeof tok);
        for (char *c = tok; *c; c++) if (*c == ',' || *c == ';') *c = ' ';
        if (strchr(tok, '*') || strchr(tok, '?')) {
            static char files[256][MAX_PATH];
            char pat[MAX_PATH];
            snprintf(pat, sizeof pat, "%s", tok);
            unquote(pat);
            int nf = expand_files(pat, files, 256);
            for (int i = 0; i < nf; i++) {
                replace_var(body, var, files[i], line, sizeof line);
                run_seq(line, io);
                if (exit_batch || exit_process) return errorlevel;
            }
        } else {
            replace_var(body, var, tok, line, sizeof line);
            run_seq(line, io);
            if (exit_batch || exit_process) return errorlevel;
        }
    }
    return errorlevel;
}

/* goto: find the label in the current batch */
static int do_goto(const char *label, io_t io)
{
    if (!cur) return 1;
    char l[256];
    snprintf(l, sizeof l, "%s", *label == ':' ? label + 1 : label);
    rtrim(l);
    if (!_stricmp(l, "eof")) { exit_batch = 1; return 0; }
    for (int i = 0; i < cur->nlines; i++) {
        char *s = skip_ws(cur->lines[i]);
        if (*s != ':' || s[1] == ':') continue;
        char name[256];
        next_token(s + 1, name, sizeof name);
        if (!_stricmp(name, l)) { cur->pc = i + 1; return 0; }
    }
    out_fmt(io.err, "The system cannot find the batch label specified - %s\r\n", l);
    exit_batch = 1;
    return 1;
}

/* start ["title"] [/d dir] [/wait] [/b] [/min] [/max] ... target [args]:
 * ShellExecuteEx, so programs, documents and URLs (roblox-studio-auth:...)
 * open the way Explorer would */
static int bi_start(char *args, io_t io)
{
    char tok[LINE_MAX_], dir[MAX_PATH] = "";
    char *p = skip_ws(args);
    int wait = 0, show = SW_SHOWNORMAL;
    int titled = 0;
    for (;;) {
        p = skip_ws(p);
        if (*p == '"' && !titled) { p = next_token(p, tok, sizeof tok); titled = 1; continue; }   /* the title */
        if (*p != '/') break;
        char *after = next_token(p, tok, sizeof tok);
        if (!_stricmp(tok, "/d")) { after = next_token(after, dir, sizeof dir); unquote(dir); }
        else if (!_strnicmp(tok, "/d", 2)) { snprintf(dir, sizeof dir, "%s", tok + 2); unquote(dir); }
        else if (!_stricmp(tok, "/wait")) wait = 1;
        else if (!_stricmp(tok, "/min")) show = SW_SHOWMINNOACTIVE;
        else if (!_stricmp(tok, "/max")) show = SW_SHOWMAXIMIZED;
        else if (!_stricmp(tok, "/b") || !_stricmp(tok, "/i") || !_stricmp(tok, "/low") || !_stricmp(tok, "/normal") ||
                 !_stricmp(tok, "/high") || !_stricmp(tok, "/realtime") || !_stricmp(tok, "/abovenormal") ||
                 !_stricmp(tok, "/belownormal") || !_stricmp(tok, "/separate") || !_stricmp(tok, "/shared")) {}
        else break;                                             /* not a switch: the target */
        p = after;
    }
    char *rest = next_token(p, tok, sizeof tok);
    unquote(tok);
    rest = skip_ws(rest);
    rtrim(rest);
    if (!tok[0]) snprintf(tok, sizeof tok, "cmd.exe");         /* plain "start": a new interpreter */

    static WCHAR wfile[LINE_MAX_], wparams[LINE_MAX_], wdir[MAX_PATH];
    MultiByteToWideChar(CP_ACP, 0, tok, -1, wfile, LINE_MAX_);
    MultiByteToWideChar(CP_ACP, 0, rest, -1, wparams, LINE_MAX_);
    MultiByteToWideChar(CP_ACP, 0, dir, -1, wdir, MAX_PATH);
    SHELLEXECUTEINFOW se;
    memset(&se, 0, sizeof se);
    se.cbSize = sizeof se;
    se.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
    se.lpFile = wfile;
    se.lpParameters = *rest ? wparams : NULL;
    se.lpDirectory = dir[0] ? wdir : NULL;
    se.nShow = show;
    if (!ShellExecuteExW(&se)) {
        DWORD e = GetLastError();
        if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND)
            out_fmt(io.err, "The system cannot find the file %s.\r\n", tok);
        else
            out_fmt(io.err, "Windows cannot open %s (error %lu).\r\n", tok, (unsigned long)e);
        return 9059;
    }
    int code = 0;
    if (se.hProcess) {
        if (wait) {
            DWORD c = 0;
            WaitForSingleObject(se.hProcess, INFINITE);
            GetExitCodeProcess(se.hProcess, &c);
            code = (int)c;
        }
        CloseHandle(se.hProcess);
    }
    return code;
}

static int run_builtin(char *cmd, io_t io, int *handled)
{
    char *p = skip_ws(cmd);
    char *args;
    *handled = 1;
#define IS(w) (word_is(p, w) && (args = p + strlen(w)))
    if (IS("echo") || (!_strnicmp(p, "echo", 4) && (p[4] == '.' || p[4] == ':') && (args = p + 4))) return bi_echo(args, io);
    if (IS("rem")) return errorlevel;
    if (IS("set")) return bi_set(args, io);
    if (IS("cd") || IS("chdir")) return bi_cd(args, io);
    if (IS("dir")) return bi_dir(args, io);
    if (IS("type")) return bi_type(args, io);
    if (IS("copy")) return bi_copy_move(args, io, 0);
    if (IS("move")) return bi_copy_move(args, io, 1);
    if (IS("del") || IS("erase")) return bi_del(args, io);
    if (IS("md") || IS("mkdir")) return bi_md(args, io);
    if (IS("rd") || IS("rmdir")) return bi_rd(args, io);
    if (IS("ren") || IS("rename")) return bi_ren(args, io);
    if (IS("cls") || IS("title") || IS("color")) return 0;
    if (IS("ver")) { out_line(io.out, "\r\nWinBridge [Version 10.0.19045]"); return 0; }
    if (IS("pause")) {
        out_s(io.out, "Press any key to continue . . . ");
        char c; DWORD got; ReadFile(io.in, &c, 1, &got, NULL);
        out_s(io.out, "\r\n");
        return errorlevel;
    }
    if (IS("setlocal")) { bi_setlocal(args); return 0; }
    if (IS("endlocal")) { bi_endlocal(); return errorlevel; }
    if (IS("pushd")) {
        char d[MAX_PATH];
        snprintf(d, sizeof d, "%s", skip_ws(args));
        rtrim(d); unquote(d);
        if (dir_sp < 32) GetCurrentDirectoryA(MAX_PATH, dir_stack[dir_sp++]);
        if (*d && !SetCurrentDirectoryA(d)) { dir_sp--; print_error(io, "The system cannot find the path specified."); return 1; }
        return 0;
    }
    if (IS("popd")) { if (dir_sp) SetCurrentDirectoryA(dir_stack[--dir_sp]); return 0; }
    if (IS("shift")) { if (cur) cur->shift++; return errorlevel; }
    if (IS("goto")) return do_goto(skip_ws(args), io);
    if (IS("exit")) {
        char *a = skip_ws(args);
        int b = 0;
        if (word_is(a, "/b")) { b = 1; a = skip_ws(a + 2); }
        int code = *a ? atoi(a) : errorlevel;
        if (b && cur) exit_batch = 1; else { exit_process = 1; exit_code = code; }
        return code;
    }
    if (IS("call")) {
        char *a = skip_ws(args);
        if (*a == ':') {
            char label[256];
            char *rest = next_token(a, label, sizeof label);
            return run_batch(cur ? cur->path : "", rest, io, 1, label + 1);
        }
        char prog[MAX_PATH], full[MAX_PATH];
        char *rest = next_token(a, prog, sizeof prog);
        unquote(prog);
        if (find_program(prog, full) && is_batch(full)) return run_batch(full, rest, io, 1, NULL);
        int h2;
        int r = run_builtin(a, io, &h2);
        return h2 ? r : run_external(a, io, 1, NULL);
    }
    if (IS("start")) return bi_start(args, io);
    if (IS("path")) {
        char *a = skip_ws(args);
        if (!*a) { char v[8192]; if (GetEnvironmentVariableA("PATH", v, sizeof v)) out_fmt(io.out, "PATH=%s\r\n", v); return 0; }
        if (*a == '=') a++;
        SetEnvironmentVariableA("PATH", a);
        return 0;
    }
#undef IS
    *handled = 0;
    return 0;
}

static int run_simple(char *cmd, io_t io, int wait, HANDLE *proc)
{
    expand_delayed(cmd);
    char *p = skip_ws(cmd);
    if (!*p || *p == ':') return errorlevel;
    if (*p == '@') p = skip_ws(p + 1);
    int handled;
    int r = run_builtin(p, io, &handled);
    if (handled) return r;
    return run_external(p, io, wait, proc);
}

/* one element: IF / FOR / ( block ) / simple command, with redirections */
static int run_element(char *e, io_t io, int wait, HANDLE *proc)
{
    char *p = skip_ws(e);
    if (*p == '@') p = skip_ws(p + 1);
    if (word_is(p, "if")) {
        p += 2;
        int ok;
        int r = eval_if(&p, &ok);
        if (!ok) { print_error(io, "The syntax of the command is incorrect."); return 1; }
        char body[LINE_MAX_], elsebody[LINE_MAX_] = "";
        int blk;
        char *after = take_body(p, body, sizeof body, &blk);
        if (blk) {
            after = skip_ws(after);
            if (word_is(after, "else")) { int b2; take_body(after + 4, elsebody, sizeof elsebody, &b2); }
        }
        if (r) run_seq(body, io);
        else if (*elsebody) run_seq(elsebody, io);
        return errorlevel;
    }
    if (word_is(p, "for")) return run_for(p + 3, io);

    io_t local = io;
    HANDLE opened[3] = { NULL, NULL, NULL };
    int rc;
    if (*p == '(') {
        char body[LINE_MAX_], tail[LINE_MAX_];
        int blk;
        char *after = take_body(p, body, sizeof body, &blk);
        snprintf(tail, sizeof tail, "%s", after);
        if (!apply_redirs(tail, &local, opened)) rc = 1;
        else { run_seq(body, local); rc = errorlevel; }
    } else {
        char cmd[LINE_MAX_];
        snprintf(cmd, sizeof cmd, "%s", p);
        rc = apply_redirs(cmd, &local, opened) ? run_simple(cmd, local, wait, proc) : 1;
    }
    for (int i = 0; i < 3; i++) if (opened[i]) CloseHandle(opened[i]);
    return rc;
}

/* a pipeline a | b | c */
static int run_pipeline(char *s, io_t io)
{
    char *parts[16];
    int n = 0;
    char *p = s;
    for (;;) {
        char *e = scan(p, NULL);
        parts[n++] = p;
        if (*e == '|' && e[1] != '|' && n < 16) { *e = 0; p = e + 1; continue; }
        break;
    }
    if (n == 1) return errorlevel = run_element(s, io, 1, NULL);

    HANDLE procs[16] = { 0 };
    HANDLE rd[16], wr[16];
    for (int i = 0; i < n - 1; i++) CreatePipe(&rd[i], &wr[i], NULL, 0);
    int is_ext[16];
    /* externals start first, so builtins writing into a pipe cannot block forever */
    for (int i = 0; i < n; i++) {
        io_t pio = io;
        if (i > 0) pio.in = rd[i - 1];
        if (i < n - 1) pio.out = wr[i];
        char *q = skip_ws(parts[i]);
        int h;
        char tmp[LINE_MAX_];
        snprintf(tmp, sizeof tmp, "%s", q);
        is_ext[i] = 0;
        char first[64];
        next_token(tmp, first, sizeof first);
        static const char *const internal[] = { "echo", "set", "cd", "dir", "type", "ver", "copy", "if", "for", "(", NULL };
        int internal_cmd = 0;
        for (int k = 0; internal[k]; k++) if (!_strnicmp(first, internal[k], strlen(internal[k]))) internal_cmd = 1;
        (void)h;
        if (!internal_cmd) { is_ext[i] = 1; run_element(parts[i], pio, 0, &procs[i]); }
    }
    for (int i = 0; i < n; i++) {
        if (is_ext[i]) continue;
        io_t pio = io;
        if (i > 0) pio.in = rd[i - 1];
        if (i < n - 1) pio.out = wr[i];
        run_element(parts[i], pio, 1, NULL);
        if (i < n - 1) { CloseHandle(wr[i]); wr[i] = NULL; }
    }
    for (int i = 0; i < n - 1; i++) { if (wr[i]) CloseHandle(wr[i]); CloseHandle(rd[i]); }
    DWORD code = (DWORD)errorlevel;
    for (int i = 0; i < n; i++) {
        if (!procs[i]) continue;
        WaitForSingleObject(procs[i], INFINITE);
        if (i == n - 1) GetExitCodeProcess(procs[i], &code);
        CloseHandle(procs[i]);
    }
    return errorlevel = (int)code;
}

/* a sequence with & && || */
static void run_seq(char *s, io_t io)
{
    char *p = s;
    int skip = 0;
    while (*p && !exit_batch && !exit_process) {
        p = skip_ws(p);
        char *e = p;
        /* find the end of the pipeline: next & && || or newline at depth 0 */
        for (;;) {
            e = scan(e, NULL);
            if (*e == '|' && e[1] != '|') { e++; continue; }
            break;
        }
        char op = 0;
        char *next = e;
        if (*e == '&' && e[1] == '&') { op = 'a'; next = e + 2; }
        else if (*e == '|' && e[1] == '|') { op = 'o'; next = e + 2; }
        else if (*e == '&' || *e == '\n') { op = '&'; next = e + 1; }
        else if (*e == ')') { next = e + 1; }
        char save = *e;
        *e = 0;
        if (!skip && *skip_ws(p)) run_pipeline(p, io);
        *e = save;
        if (op == 'a') skip = errorlevel != 0;
        else if (op == 'o') skip = errorlevel == 0;
        else skip = 0;
        if (!*e) break;
        p = next;
    }
}

/* ---------------- batch files ---------------- */

static char **read_lines(const char *path, int *count)
{
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    DWORD size = GetFileSize(h, NULL), got = 0;
    char *buf = malloc(size + 1);
    ReadFile(h, buf, size, &got, NULL);
    CloseHandle(h);
    buf[got] = 0;
    int cap = 64, n = 0;
    char **lines = malloc(cap * sizeof *lines);
    for (char *p = buf; *p; ) {
        char *e = p;
        while (*e && *e != '\n') e++;
        size_t len = (size_t)(e - p);
        char *line = malloc(len + 1);
        memcpy(line, p, len);
        line[len] = 0;
        rtrim(line);
        if (n == cap) { cap *= 2; lines = realloc(lines, cap * sizeof *lines); }
        lines[n++] = line;
        p = *e ? e + 1 : e;
    }
    free(buf);
    *count = n;
    return lines;
}

static int paren_depth(const char *s)
{
    int d = 0, q = 0;
    for (; *s; s++) {
        if (*s == '"') q = !q;
        if (q) continue;
        if (*s == '(') d++;
        else if (*s == ')') d--;
    }
    return d;
}

static void split_args(batch_t *b, char *args)
{
    char tok[MAX_PATH];
    char *p = args;
    while (b->nargs < 64 && *(p = skip_ws(p))) {
        p = next_token(p, tok, sizeof tok);
        b->args[b->nargs++] = _strdup(tok);
    }
}

static int run_batch(const char *path, char *args, io_t io, int is_call, const char *label)
{
    batch_t *b = calloc(1, sizeof *b);
    char full[MAX_PATH];
    if (!GetFullPathNameA(path, MAX_PATH, full, NULL)) snprintf(full, sizeof full, "%s", path);
    b->lines = read_lines(full, &b->nlines);
    if (!b->lines) { print_error(io, "The batch file cannot be found."); free(b); return 1; }
    snprintf(b->path, sizeof b->path, "%s", full);
    b->args[b->nargs++] = _strdup(label ? label : path);
    if (label) {
        char lbl[260];
        snprintf(lbl, sizeof lbl, ":%s", label);
        b->args[0] = _strdup(lbl);
    }
    split_args(b, args ? args : (char *)"");
    b->parent = cur;
    b->is_call_label = label != NULL;
    cur = b;
    if (label && do_goto(label, io)) { cur = b->parent; return 1; }

    int saved_exit = exit_batch;
    exit_batch = 0;
    char line[LINE_MAX_], exp[LINE_MAX_];
    while (b->pc < b->nlines && !exit_batch && !exit_process) {
        snprintf(line, sizeof line, "%s", b->lines[b->pc++]);
        /* a ( block ) continues on the following lines */
        while (paren_depth(line) > 0 && b->pc < b->nlines) {
            size_t l = strlen(line);
            snprintf(line + l, sizeof line - l, "\n%s", b->lines[b->pc++]);
        }
        char *s = skip_ws(line);
        if (!*s || *s == ':') continue;
        int quiet = *s == '@';
        expand(s, exp, sizeof exp, 1);
        if (echo_on && !quiet) {
            char cwd[MAX_PATH];
            GetCurrentDirectoryA(MAX_PATH, cwd);
            out_fmt(io.out, "\r\n%s>%s\r\n", cwd, exp);
        }
        run_seq(exp, io);
    }
    exit_batch = saved_exit && !is_call ? saved_exit : 0;
    cur = b->parent;
    for (int i = 0; i < b->nlines; i++) free(b->lines[i]);
    free(b->lines);
    for (int i = 0; i < b->nargs; i++) free(b->args[i]);
    free(b);
    return errorlevel;
}

/* ---------------- main ---------------- */

static void interactive(io_t io)
{
    char line[LINE_MAX_], exp[LINE_MAX_];
    for (;;) {
        char cwd[MAX_PATH];
        GetCurrentDirectoryA(MAX_PATH, cwd);
        out_fmt(io.out, "%s>", cwd);
        size_t n = 0;
        char c;
        DWORD got;
        int eof = 1;
        while (n < sizeof line - 1 && ReadFile(io.in, &c, 1, &got, NULL) && got) {
            eof = 0;
            if (c == '\n') break;
            if (c != '\r') line[n++] = c;
        }
        line[n] = 0;
        if (eof && !n) { out_s(io.out, "\r\n"); return; }
        expand(line, exp, sizeof exp, 0);
        run_seq(exp, io);
        if (exit_process) return;
        out_s(io.out, "\r\n");
    }
}

int main(void)
{
    io_t io = { GetStdHandle(STD_INPUT_HANDLE), GetStdHandle(STD_OUTPUT_HANDLE), GetStdHandle(STD_ERROR_HANDLE) };
    char *cl = GetCommandLineA();
    char tok[MAX_PATH];
    char *p = next_token(cl, tok, sizeof tok);       /* program name */
    p = skip_ws(p);
    int keep = 0;
    if (word_is(p, "/c") || (keep = word_is(p, "/k"))) {
        char line[LINE_MAX_], exp[LINE_MAX_];
        snprintf(line, sizeof line, "%s", skip_ws(p + 2));
        /* cmd /c "x y": strip the outer quotes when there are exactly two */
        size_t n = strlen(line);
        int quotes = 0;
        for (char *q = line; *q; q++) quotes += *q == '"';
        if (n >= 2 && line[0] == '"' && line[n - 1] == '"' && quotes == 2) { memmove(line, line + 1, n - 2); line[n - 2] = 0; }
        echo_on = 0;
        expand(line, exp, sizeof exp, 0);
        run_seq(exp, io);
        if (!keep || exit_process) return exit_process ? exit_code : errorlevel;
        echo_on = 1;
    }
    interactive(io);
    return exit_process ? exit_code : errorlevel;
}
