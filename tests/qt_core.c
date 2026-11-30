/* qt_core.c - Roblox Studio's own Qt5Core.dll and MSVC CRT (ucrtbase,
 * vcruntime140, msvcp140) on WinBridge, called from C by their MSVC
 * mangled names: CRT and Qt start-up (DllMain, static constructors),
 * QString, PCRE2 regular expressions, QCoreApplication with its Win32
 * event dispatcher, and a C++ exception thrown through Qt's event loop,
 * whose __CxxFrameHandler4 runs Qt's destructors while it unwinds.
 *
 * Needs a Studio install: the directory comes in WBTEST_STUDIO (a Linux
 * path; `make test` sets it when it finds one).
 *
 * MSVC x64 ABI notes for calling from C: a class with a destructor
 * (QString, QByteArray...) comes back through a hidden pointer, passed
 * first for static functions and after `this` for members; the function
 * returns that pointer.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "testlib.h"

TESTLIB_CRT

typedef struct { void *d; } QString, QByteArray, QRegularExpression, QRegularExpressionMatch;
typedef struct { int ref, size; unsigned alloc; long long offset; } QArrayData;   /* Qt 5 */

static HMODULE qt;

static void *sym(const char *name)
{
    void *p = (void *)GetProcAddress(qt, name);
    if (!p) { t_out("FAIL  missing export "); t_out(name); t_out("\n"); t_failures++; }
    return p;
}

#define FN(var, type, name) __typeof__(type) var = (__typeof__(type))sym(name); if (!var) return

/* ---------------- QString helpers ---------------- */

typedef QString *(*fromUtf8_fn)(QString *, const char *, int);
typedef QByteArray *(*toUtf8_fn)(QByteArray *, const QString *);
typedef void (*dtor_fn)(void *);

static fromUtf8_fn qs_from;
static toUtf8_fn qs_utf8;
static dtor_fn qs_dtor, qba_dtor;

static const char *ba_data(const QByteArray *b, int *len)
{
    const QArrayData *d = b->d;
    *len = d->size;
    return (const char *)d + d->offset;
}

/* prints a QString as UTF-8; up to the first newline if first_line */
static void out_qs(const QString *s, int first_line)
{
    QByteArray b;
    qs_utf8(&b, s);
    int n;
    const char *p = ba_data(&b, &n);
    char buf[256];
    int k = 0;
    for (; k < n && k < 255 && !(first_line && p[k] == '\n'); k++) buf[k] = p[k];
    buf[k] = 0;
    t_out(buf);
    qba_dtor(&b);
}

static int qs_equals(const QString *s, const char *want)
{
    QByteArray b;
    qs_utf8(&b, s);
    int n;
    const char *p = ba_data(&b, &n);
    int ok = n == (int)t_strlen(want);
    for (int i = 0; ok && i < n; i++) ok = p[i] == want[i];
    qba_dtor(&b);
    return ok;
}

static void check_qs(const QString *s, const char *want, const char *what)
{
    int ok = qs_equals(s, want);
    t_out(ok ? "PASS  " : "FAIL  ");
    t_out(what);
    t_out(" = \"");
    out_qs(s, 0);
    t_out("\"\n");
    if (!ok) t_failures++;
}

/* ---------------- message handler ---------------- */

static int warnings;
static int saw_exception_warning;

static void msg_handler(int type, const void *ctx, const QString *msg)
{
    (void)ctx;
    warnings++;
    t_out(type == 1 ? "qWarning: " : "qMessage: ");
    out_qs(msg, 1);
    t_out("\n");
    QByteArray b;
    qs_utf8(&b, msg);
    int n;
    const char *p = ba_data(&b, &n);
    static const char want[] = "Qt has caught an exception";
    int ok = n >= (int)sizeof want - 1;
    for (int i = 0; ok && i < (int)sizeof want - 1; i++) ok = p[i] == want[i];
    if (ok) saw_exception_warning = 1;
    qba_dtor(&b);
}

/* ---------------- a C++ exception from C ---------------- */

/* The MSVC throw descriptors, x64 flavour: image-relative offsets from
 * the module holding the ThrowInfo (vcruntime finds it with
 * RtlPcToFileHeader). They live in this exe; the offsets are filled at
 * run time. The thrown type is int (".H"). */
static struct { const void *vftable; void *spare; char name[4]; } td_int = { NULL, NULL, ".H" };
static struct { unsigned properties; int type; int mdisp, pdisp, vdisp; int size; int copy; } ct_int;
static struct { int count; int types[1]; } cta_int;
static struct { unsigned attributes; int unwind, forward_compat, catchable; } ti_int;

static int rva(const void *p) { return (int)((const char *)p - (const char *)GetModuleHandleW(NULL)); }

typedef void (*cxxthrow_fn)(void *, void *);
static cxxthrow_fn cxx_throw;
static int thrown_value = 42;

static void setup_throw_info(void)
{
    static const void *dummy_vtable[1];
    td_int.vftable = dummy_vtable;
    ct_int.properties = 1;                  /* CT_IsSimpleType */
    ct_int.type = rva(&td_int);
    ct_int.pdisp = -1;
    ct_int.size = sizeof(int);
    cta_int.count = 1;
    cta_int.types[0] = rva(&ct_int);
    ti_int.catchable = rva(&cta_int);
}

/* ---------------- native event filter (a C++ object built by hand) ---------------- */

#define WM_THROW (WM_APP + 7)

typedef struct { const void *const *vtbl; void *d; } NativeFilter;

static int filter_calls;

static void *filter_dtor(NativeFilter *self, unsigned flags) { (void)flags; return self; }

static unsigned char filter_event(NativeFilter *self, const QByteArray *type, void *message, long *result)
{
    (void)self; (void)type; (void)result;
    filter_calls++;
    const MSG *m = message;
    if (m && m->message == WM_THROW) cxx_throw(&thrown_value, &ti_int);
    return 0;
}

static const void *const filter_vtbl[2] = { (const void *)filter_dtor, (const void *)filter_event };
static NativeFilter filter = { filter_vtbl, NULL };

typedef int (*exec_fn)(void);
static exec_fn app_exec;

static void run_exec(void *arg) { (void)arg; app_exec(); }

DWORD guarded_call(void (*fn)(void *), void *arg);

/* ---------------- the tests ---------------- */

static void test_strings(void)
{
    FN(to_upper, QString *(*)(QString *, const QString *), "?toUpper_helper@QString@@CA?AV1@AEBV1@@Z");
    FN(num_d, QString *(*)(QString *, double, char, int), "?number@QString@@SA?AV1@NDH@Z");
    FN(num_i, QString *(*)(QString *, int, int), "?number@QString@@SA?AV1@HH@Z");
    FN(arg_i, QString *(*)(const QString *, QString *, int, int, int, unsigned short), "?arg@QString@@QEBA?AV1@HHHVQChar@@@Z");

    QString s, u, n;
    qs_from(&s, "winbridge \xC3\xA7 \xE2\x9C\x93", -1);
    check_qs(&s, "winbridge \xC3\xA7 \xE2\x9C\x93", "QString::fromUtf8 round trip");
    to_upper(&u, &s);
    check_qs(&u, "WINBRIDGE \xC3\x87 \xE2\x9C\x93", "QString::toUpper");
    qs_dtor(&u);
    qs_dtor(&s);

    num_d(&n, 3.25, 'g', 6);
    check_qs(&n, "3.25", "QString::number(3.25)");
    qs_dtor(&n);
    num_d(&n, 1.0 / 3.0, 'f', 4);
    check_qs(&n, "0.3333", "QString::number(1/3, 'f', 4)");
    qs_dtor(&n);
    num_i(&n, -42, 16);
    check_qs(&n, "ffffffffffffffd6", "QString::number(-42, 16)");   /* Qt 5: two's complement */
    qs_dtor(&n);

    QString tmpl, out;
    qs_from(&tmpl, "value=%1;", -1);
    arg_i(&tmpl, &out, 7, 4, 10, '.');
    check_qs(&out, "value=...7;", "QString::arg(7, 4, 10, '.')");
    qs_dtor(&out);
    qs_dtor(&tmpl);
}

static void test_regex(void)
{
    FN(re_ctor, void (*)(QRegularExpression *, const QString *, int),
       "??0QRegularExpression@@QEAA@AEBVQString@@V?$QFlags@W4PatternOption@QRegularExpression@@@@@Z");
    FN(re_dtor, dtor_fn, "??1QRegularExpression@@QEAA@XZ");
    FN(re_match, QRegularExpressionMatch *(*)(const QRegularExpression *, QRegularExpressionMatch *, const QString *, int, int, int),
       "?match@QRegularExpression@@QEBA?AVQRegularExpressionMatch@@AEBVQString@@HW4MatchType@1@V?$QFlags@W4MatchOption@QRegularExpression@@@@@Z");
    FN(m_has, unsigned char (*)(const QRegularExpressionMatch *), "?hasMatch@QRegularExpressionMatch@@QEBA_NXZ");
    FN(m_cap, QString *(*)(const QRegularExpressionMatch *, QString *, int), "?captured@QRegularExpressionMatch@@QEBA?AVQString@@H@Z");
    FN(m_dtor, dtor_fn, "??1QRegularExpressionMatch@@QEAA@XZ");

    QString pat, subject, cap;
    QRegularExpression re;
    QRegularExpressionMatch m;
    qs_from(&pat, "(\\d+)-(\\w+)", -1);
    qs_from(&subject, "id 42-abc, 7-x", -1);
    re_ctor(&re, &pat, 0);
    re_match(&re, &m, &subject, 0, 0, 0);
    t_check(m_has(&m), "QRegularExpression::match finds a match", 0);
    m_cap(&m, &cap, 1);
    check_qs(&cap, "42", "captured(1)");
    qs_dtor(&cap);
    m_cap(&m, &cap, 2);
    check_qs(&cap, "abc", "captured(2)");
    qs_dtor(&cap);
    m_dtor(&m);
    re_match(&re, &m, &subject, 10, 0, 0);
    m_cap(&m, &cap, 0);
    check_qs(&cap, "7-x", "match from offset 10, captured(0)");
    qs_dtor(&cap);
    m_dtor(&m);
    re_dtor(&re);
    qs_dtor(&subject);
    qs_dtor(&pat);
}

static int qt_version_number(const char *v)
{
    int parts[3] = { 0, 0, 0 }, i = 0;
    for (; *v && i < 3; v++) {
        if (*v == '.') i++;
        else if (*v >= '0' && *v <= '9') parts[i] = parts[i] * 10 + (*v - '0');
        else break;
    }
    return parts[0] << 16 | parts[1] << 8 | parts[2];
}

static void test_application(const char *version)
{
    FN(app_ctor, void (*)(void *, int *, char **, int), "??0QCoreApplication@@QEAA@AEAHPEAPEADH@Z");
    FN(app_dtor, dtor_fn, "??1QCoreApplication@@UEAA@XZ");
    FN(app_dir, QString *(*)(QString *), "?applicationDirPath@QCoreApplication@@SA?AVQString@@XZ");
    FN(install_handler, void *(*)(void *), "?qInstallMessageHandler@@YAP6AXW4QtMsgType@@AEBVQMessageLogContext@@AEBVQString@@@ZP6AX012@Z@Z");
    FN(install_filter, void (*)(void *, NativeFilter *), "?installNativeEventFilter@QCoreApplication@@QEAAXPEAVQAbstractNativeEventFilter@@@Z");
    app_exec = (exec_fn)sym("?exec@QCoreApplication@@SAHXZ");
    HMODULE vcrt = GetModuleHandleW(L"vcruntime140.dll");
    cxx_throw = vcrt ? (cxxthrow_fn)GetProcAddress(vcrt, "_CxxThrowException") : NULL;
    t_check(cxx_throw != NULL, "vcruntime140 _CxxThrowException", 0);
    if (!app_exec || !cxx_throw) return;

    install_handler((void *)msg_handler);

    static int argc = 1;
    static char arg0[] = "qt_core";
    static char *argv[] = { arg0, NULL };
    static void *app[16];                   /* QCoreApplication: vptr + d_ptr, with room */
    app_ctor(app, &argc, argv, qt_version_number(version));
    t_check(app[0] != NULL, "QCoreApplication constructed", 0);

    QString dir;
    app_dir(&dir);
    QByteArray b;
    qs_utf8(&b, &dir);
    int n;
    const char *p = ba_data(&b, &n);
    t_check(n > 6 && p[n - 6] == '/' && p[n - 5] == 't' && p[n - 1] == 's', "applicationDirPath ends in /tests", (unsigned)n);
    qba_dtor(&b);
    qs_dtor(&dir);

    /* the first message the dispatcher pulls throws an int through
     * QEventDispatcherWin32::processEvents, QEventLoop::exec and
     * QCoreApplication::exec; the __except in guarded_call stops it */
    setup_throw_info();
    install_filter(app, &filter);
    PostThreadMessageW(GetCurrentThreadId(), WM_THROW, 0, 0);
    DWORD code = guarded_call(run_exec, NULL);
    t_check(code == 0xE06D7363, "C++ exception from the event loop reaches the __except", code);
    t_check(filter_calls >= 1, "native event filter called by the Win32 dispatcher", (unsigned)filter_calls);
    t_check(saw_exception_warning, "QEventLoop's destructor ran during the unwind (its warning)", (unsigned)warnings);

    app_dtor(app);
    t_check(1, "QCoreApplication destroyed", 0);
}

void start(void)
{
    WCHAR dir[300], path[340];
    DWORD n = GetEnvironmentVariableW(L"WBTEST_STUDIO", dir, 300);
    if (!n || n >= 300) {
        t_out("SKIP  WBTEST_STUDIO not set (no Roblox Studio install)\n");
        ExitProcess(0);
    }
    /* a Linux path goes through Z:; a Windows one (running on Windows itself) stays */
    int k = 0;
    if (dir[0] == '/') {
        path[k++] = 'Z';
        path[k++] = ':';
    }
    for (DWORD i = 0; i < n; i++) path[k++] = dir[i] == '/' ? '\\' : dir[i];
    static const WCHAR leaf[] = L"\\Qt5Core.dll";
    for (int i = 0; leaf[i]; i++) path[k++] = leaf[i];
    path[k] = 0;

    qt = LoadLibraryExW(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    t_check(qt != NULL, "LoadLibraryEx Qt5Core.dll (with ucrtbase, vcruntime140, msvcp140)", GetLastError());
    if (!qt) ExitProcess(1);
    t_check(GetModuleHandleW(L"ucrtbase.dll") != NULL, "ucrtbase.dll loaded", 0);
    t_check(GetModuleHandleW(L"msvcp140.dll") != NULL, "msvcp140.dll loaded", 0);

    const char *(*version)(void) = (const char *(*)(void))sym("qVersion");
    qs_from = (fromUtf8_fn)sym("?fromUtf8@QString@@SA?AV1@PEBDH@Z");
    qs_utf8 = (toUtf8_fn)sym("?toUtf8_helper@QString@@CA?AVQByteArray@@AEBV1@@Z");
    qs_dtor = (dtor_fn)sym("??1QString@@QEAA@XZ");
    qba_dtor = (dtor_fn)sym("??1QByteArray@@QEAA@XZ");
    if (!version || !qs_from || !qs_utf8 || !qs_dtor || !qba_dtor) ExitProcess(1);

    const char *v = version();
    t_check(v && v[0] == '5' && v[1] == '.', "qVersion() is Qt 5", 0);

    test_strings();
    test_regex();
    test_application(v);

    t_out(t_failures ? "qt_core: FAILED\n" : "qt_core: all passed\n");
    ExitProcess(t_failures ? 1 : 0);
}
