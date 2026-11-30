/* main.c - msvcrt startup, exit, atexit, locks, errno, args, environment,
 * locale (C only), signals.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "crt.h"

/* ---------------- exported data ---------------- */

CRT int    _commode = 0;
CRT int    _fmode = 0;
CRT char **__initenv;
CRT WCHAR **__winitenv;
CRT int    __mb_cur_max = 1;
CRT int    __argc;
CRT char **__argv;
CRT WCHAR **__wargv;
CRT char **_environ;
CRT WCHAR **_wenviron;

static char  *empty_env[1];
static WCHAR *empty_wenv[1];

/* ---------------- per-thread data ---------------- */

static DWORD td_slot = 0xFFFFFFFF;

crt_thread *crt_td(void)
{
    crt_thread *t = TlsGetValue(td_slot);
    if (!t) {
        t = RtlAllocateHeap(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *t);
        if (!t) { static crt_thread fallback; return &fallback; }
        t->rand_state = 1;
        TlsSetValue(td_slot, t);
    }
    return t;
}

CRT int           *_errno(void)     { return &crt_td()->err; }
CRT unsigned long *__doserrno(void) { return &crt_td()->doserr; }
void crt_set_errno(int e)           { crt_td()->err = e; }

/* ---------------- locks ---------------- */

static RTL_CRITICAL_SECTION locks[64];

void crt_lock(int n)   { if (n >= 0 && n < 64) RtlEnterCriticalSection(&locks[n]); }
void crt_unlock(int n) { if (n >= 0 && n < 64) RtlLeaveCriticalSection(&locks[n]); }
CRT void _lock(int n)   { crt_lock(n); }
CRT void _unlock(int n) { crt_unlock(n); }

/* ---------------- command line ---------------- */

/* Windows rules (CommandLineToArgvW): quotes group, 2n backslashes + quote
 * = n backslashes and a quote toggle, 2n+1 = n backslashes + literal quote. */
static int parse_cmdline(const WCHAR *cmd, WCHAR ***out)
{
    size_t len = wcslen(cmd);
    WCHAR **argv = RtlAllocateHeap(GetProcessHeap(), 0, (len + 2) * sizeof(WCHAR *) + (len + 1) * 2 * sizeof(WCHAR));
    if (!argv) return 0;
    WCHAR *buf = (WCHAR *)(argv + len + 2);
    int argc = 0;
    const WCHAR *p = cmd;
    while (*p) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        argv[argc++] = buf;
        int quoted = 0;
        for (;;) {
            size_t bs = 0;
            while (*p == '\\') { bs++; p++; }
            if (*p == '"') {
                for (size_t i = 0; i < bs / 2; i++) *buf++ = '\\';
                if (bs % 2) { *buf++ = '"'; p++; continue; }
                p++;
                if (quoted && *p == '"') { *buf++ = '"'; p++; continue; }  /* "" inside quotes */
                quoted = !quoted;
                continue;
            }
            for (size_t i = 0; i < bs; i++) *buf++ = '\\';
            if (!*p || (!quoted && (*p == ' ' || *p == '\t'))) break;
            *buf++ = *p++;
        }
        *buf++ = 0;
    }
    argv[argc] = NULL;
    *out = argv;
    return argc;
}

static char *w_to_utf8(const WCHAR *w)
{
    int n = WideCharToMultiByte(65001, 0, w, -1, NULL, 0, NULL, NULL);
    char *a = malloc(n > 0 ? (size_t)n : 1);
    if (a) WideCharToMultiByte(65001, 0, w, -1, a, n, NULL, NULL);
    return a;
}

/* ---------------- environment ----------------
 * msvcrt keeps its own copy (environ / _wenviron), built from the Win32
 * block at startup; _putenv updates both the copy and the process block. */

static size_t env_count;

static void init_env(void)
{
    WCHAR *blk = GetEnvironmentStringsW();
    size_t n = 0;
    for (WCHAR *p = blk; p && *p; p += wcslen(p) + 1) if (*p != '=') n++;
    char **a = malloc((n + 1) * sizeof *a);
    WCHAR **w = malloc((n + 1) * sizeof *w);
    if (!a || !w) { _environ = __initenv = empty_env; _wenviron = __winitenv = empty_wenv; return; }
    size_t i = 0;
    for (WCHAR *p = blk; p && *p; p += wcslen(p) + 1) {
        if (*p == '=') continue;                     /* "=C:=C:\dir" entries are hidden from the CRT */
        size_t len = (wcslen(p) + 1) * sizeof(WCHAR);
        w[i] = malloc(len);
        if (w[i]) memcpy(w[i], p, len);
        a[i] = w_to_utf8(p);
        i++;
    }
    a[i] = NULL;
    w[i] = NULL;
    env_count = i;
    if (blk) FreeEnvironmentStringsW(blk);
    _environ = __initenv = a;
    _wenviron = __winitenv = w;
}

static int env_match(const char *entry, const char *name, size_t nlen)
{
    for (size_t i = 0; i < nlen; i++) {
        char x = entry[i], y = name[i];
        if (x >= 'a' && x <= 'z') x -= 32;
        if (y >= 'a' && y <= 'z') y -= 32;
        if (x != y || !x) return 0;
    }
    return entry[nlen] == '=';
}

static void init_args(void);

CRT char *getenv(const char *name)
{
    init_args();
    size_t n = strlen(name);
    if (!n || strchr(name, '=')) return NULL;
    for (char **e = _environ; e && *e; e++) if (env_match(*e, name, n)) return *e + n + 1;
    return NULL;
}

CRT WCHAR *_wgetenv(const WCHAR *name)
{
    char *a = w_to_utf8(name);
    char *v = a ? getenv(a) : NULL;
    WCHAR *r = NULL;
    if (v) {                                         /* find the matching wide entry */
        size_t n = strlen(a);
        for (size_t i = 0; i < env_count; i++)
            if (env_match(_environ[i], a, n)) { r = _wenviron[i] + n + 1; break; }
    }
    free(a);
    return r;
}

CRT int _putenv(const char *def)
{
    init_args();
    const char *eq = strchr(def, '=');
    if (!eq || eq == def) { crt_set_errno(EINVAL); return -1; }
    size_t nlen = (size_t)(eq - def);
    char name[256];
    if (nlen >= sizeof name) { crt_set_errno(EINVAL); return -1; }
    memcpy(name, def, nlen);
    name[nlen] = 0;
    int remove = !eq[1];

    crt_lock(LOCK_EXIT);
    size_t i = 0;
    while (i < env_count && !env_match(_environ[i], name, nlen)) i++;
    if (remove) {
        if (i < env_count) {
            free(_environ[i]); free(_wenviron[i]);
            _environ[i] = _environ[env_count - 1];
            _wenviron[i] = _wenviron[env_count - 1];
            env_count--;
            _environ[env_count] = NULL;
            _wenviron[env_count] = NULL;
        }
    } else {
        char *copy = malloc(strlen(def) + 1);
        int wn = MultiByteToWideChar(65001, 0, def, -1, NULL, 0);
        WCHAR *wcopy = malloc((size_t)wn * 2);
        if (!copy || !wcopy) { crt_unlock(LOCK_EXIT); free(copy); free(wcopy); return -1; }
        strcpy(copy, def);
        MultiByteToWideChar(65001, 0, def, -1, wcopy, wn);
        if (i == env_count) {
            char **na = realloc(_environ, (env_count + 2) * sizeof *na);
            WCHAR **nw = realloc(_wenviron, (env_count + 2) * sizeof *nw);
            if (na) _environ = __initenv = na;
            if (nw) _wenviron = __winitenv = nw;
            if (!na || !nw) { crt_unlock(LOCK_EXIT); return -1; }
            env_count++;
            _environ[env_count] = NULL;
            _wenviron[env_count] = NULL;
        } else {
            free(_environ[i]); free(_wenviron[i]);
        }
        _environ[i] = copy;
        _wenviron[i] = wcopy;
    }
    crt_unlock(LOCK_EXIT);
    SetEnvironmentVariableA(name, remove ? NULL : eq + 1);
    return 0;
}

static void init_args(void)
{
    if (__wargv) return;
    __argc = parse_cmdline(GetCommandLineW(), &__wargv);
    __argv = malloc(((size_t)__argc + 1) * sizeof(char *));
    for (int i = 0; i < __argc; i++) __argv[i] = w_to_utf8(__wargv[i]);
    __argv[__argc] = NULL;
    init_env();
}

typedef struct { int newmode; } _startupinfo;

CRT int __getmainargs(int *argc, char ***argv, char ***env, int expand, _startupinfo *si)
{
    (void)expand; (void)si;
    init_args();
    *argc = __argc;
    *argv = __argv;
    *env = _environ;
    return 0;
}

CRT int __wgetmainargs(int *argc, WCHAR ***argv, WCHAR ***env, int expand, _startupinfo *si)
{
    (void)expand; (void)si;
    init_args();
    *argc = __argc;
    *argv = __wargv;
    *env = _wenviron;
    return 0;
}

CRT int    *__p___argc(void)    { init_args(); return &__argc; }
CRT char ***__p___argv(void)    { init_args(); return &__argv; }
CRT WCHAR ***__p___wargv(void)  { init_args(); return &__wargv; }
CRT char ***__p__environ(void)  { init_args(); return &_environ; }
CRT WCHAR ***__p__wenviron(void){ init_args(); return &_wenviron; }
CRT int    *__p__commode(void)  { return &_commode; }
CRT int    *__p__fmode(void)    { return &_fmode; }


CRT void __set_app_type(int type)           { (void)type; }
CRT void __setusermatherr(void *handler)    { (void)handler; }

/* ---------------- initializers / exit ---------------- */

typedef void (*vfn)(void);
typedef int  (*ifn)(void);

CRT void _initterm(vfn *start, vfn *end)
{
    for (; start < end; start++) if (*start) (*start)();
}

CRT int _initterm_e(ifn *start, ifn *end)
{
    for (; start < end; start++) if (*start) { int r = (*start)(); if (r) return r; }
    return 0;
}

static vfn *exit_table;
static size_t exit_count, exit_cap;

CRT vfn _onexit(vfn fn)
{
    crt_lock(LOCK_EXIT);
    if (exit_count == exit_cap) {
        size_t ncap = exit_cap ? exit_cap * 2 : 32;
        vfn *n = realloc(exit_table, ncap * sizeof *n);
        if (!n) { crt_unlock(LOCK_EXIT); return NULL; }
        exit_table = n;
        exit_cap = ncap;
    }
    exit_table[exit_count++] = fn;
    crt_unlock(LOCK_EXIT);
    return fn;
}

CRT int atexit(vfn fn) { return _onexit(fn) ? 0 : -1; }

/* DLL-local onexit tables (mingw DLL startup code) */
CRT vfn __dllonexit(vfn fn, vfn **begin, vfn **end)
{
    size_t n = (size_t)(*end - *begin);
    vfn *t = realloc(*begin, (n + 1) * sizeof *t);
    if (!t) return NULL;
    t[n] = fn;
    *begin = t;
    *end = t + n + 1;
    return fn;
}

static void run_exit_table(void)
{
    for (;;) {
        crt_lock(LOCK_EXIT);
        vfn fn = exit_count ? exit_table[--exit_count] : NULL;
        crt_unlock(LOCK_EXIT);
        if (!fn) break;
        fn();
    }
}

CRT void _cexit(void)  { run_exit_table(); crt_flush_all(); }
CRT void _c_exit(void) { crt_flush_all(); }

CRT __attribute__((noreturn)) void exit(int code)
{
    _cexit();
    ExitProcess((UINT)code);
}

CRT __attribute__((noreturn)) void _exit(int code)
{
    crt_flush_all();
    ExitProcess((UINT)code);
}

static void err_out(const char *s)
{
    DWORD w;
    WriteFile(GetStdHandle(STD_ERROR_HANDLE), s, (DWORD)strlen(s), &w, NULL);
}

/* ---------------- signals ---------------- */

typedef void (*sighandler)(int);
#define SIGINT 2
#define SIGILL 4
#define SIGFPE 8
#define SIGSEGV 11
#define SIGTERM 15
#define SIGBREAK 21
#define SIGABRT 22
#define SIG_DFL ((sighandler)0)
#define SIG_IGN ((sighandler)1)
#define SIG_ERR ((sighandler)-1)

static sighandler sig_table[23];

CRT sighandler signal(int sig, sighandler h)
{
    switch (sig) {
    case SIGINT: case SIGILL: case SIGFPE: case SIGSEGV: case SIGTERM: case SIGBREAK: case SIGABRT: break;
    default: crt_set_errno(EINVAL); return SIG_ERR;
    }
    sighandler prev = sig_table[sig];
    sig_table[sig] = h;
    return prev;
}

CRT __attribute__((noreturn)) void abort(void);

CRT int raise(int sig)
{
    if (sig < 0 || sig > 22) return -1;
    sighandler h = sig_table[sig];
    if (h == SIG_IGN) return 0;
    if (h == SIG_DFL) {
        if (sig == SIGABRT) {
            err_out("\nThis application has requested the Runtime to terminate it in an unusual way.\n"
                    "Please contact the application's support team for more information.\n");
            ExitProcess(3);
        }
        ExitProcess(3);
    }
    sig_table[sig] = SIG_DFL;    /* msvcrt resets to default before calling */
    h(sig);
    return 0;
}

CRT __attribute__((noreturn)) void abort(void)
{
    raise(SIGABRT);
    ExitProcess(3);
}

CRT __attribute__((noreturn)) void _amsg_exit(int rterr)
{
    (void)rterr;
    err_out("runtime error\n");
    _exit(255);
}

CRT void _assert(const char *msg, const char *file, unsigned line)
{
    char buf[64];
    err_out("Assertion failed: ");
    err_out(msg);
    err_out(", file ");
    err_out(file);
    int i = 63;
    buf[i] = 0;
    do { buf[--i] = (char)('0' + line % 10); line /= 10; } while (line);
    err_out(", line ");
    err_out(buf + i);
    err_out("\n");
    abort();
}

/* ---------------- locale: "C" only ---------------- */

struct lconv {
    char *decimal_point, *thousands_sep, *grouping, *int_curr_symbol, *currency_symbol,
         *mon_decimal_point, *mon_thousands_sep, *mon_grouping, *positive_sign, *negative_sign;
    char int_frac_digits, frac_digits, p_cs_precedes, p_sep_by_space, n_cs_precedes,
         n_sep_by_space, p_sign_posn, n_sign_posn;
};

static struct lconv c_lconv = { ".", "", "", "", "", "", "", "", "", "",
                                127, 127, 127, 127, 127, 127, 127, 127 };

CRT struct lconv *localeconv(void) { return &c_lconv; }

CRT char *setlocale(int category, const char *locale)
{
    (void)category;
    static char c[] = "C";
    if (!locale || !*locale || !strcmp(locale, "C")) return c;
    return NULL;   /* other locales: not supported yet */
}

CRT unsigned ___lc_codepage_func(void) { return 0; }   /* "C" locale */
CRT int      ___mb_cur_max_func(void)  { return __mb_cur_max; }
CRT unsigned short **__pctype_func(void);

/* ---------------- DLL entry ---------------- */

int __stdcall DllMainCRTStartup(void *module, DWORD reason, void *reserved)
{
    (void)module; (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        extern void crt_ctype_init(void);
        crt_ctype_init();              /* _pctype is exported data: fill it before anyone reads it */
        td_slot = TlsAlloc();
        for (int i = 0; i < 64; i++) RtlInitializeCriticalSection(&locks[i]);
    } else if (reason == DLL_THREAD_DETACH) {
        crt_thread *t = TlsGetValue(td_slot);
        if (t) { RtlFreeHeap(GetProcessHeap(), 0, t); TlsSetValue(td_slot, NULL); }
    } else if (reason == DLL_PROCESS_DETACH) {
        crt_flush_all();
    }
    return 1;
}
