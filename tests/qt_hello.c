/* qt_hello.c - Roblox Studio's own Qt Widgets on WinBridge: QApplication
 * with the qwindows platform plugin from Studio's Plugins/Qt5, a top-level
 * QWidget with a QPushButton and a QLineEdit, shown as a real HWND; a
 * mouse click (posted WM_LBUTTON*) toggles the button and posted key
 * presses (WM_KEYDOWN, TranslateMessage makes the WM_CHAR) type into the
 * line edit. All by the DLLs' MSVC mangled names, from C.
 *
 * Needs a Studio install: the directory comes in WBTEST_STUDIO. Qt's own
 * messages go to stderr (they differ between machines); stdout is the
 * fixed report, recorded on native Windows.
 *
 * MSVC x64 ABI: a returned QString comes back through a hidden pointer
 * (after `this` for members). Widgets are kept in static storage and the
 * children are destroyed before their parent, so Qt never deletes them.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "testlib.h"

TESTLIB_CRT

typedef struct { void *d; } QString, QByteArray;
typedef struct { int ref, size; unsigned alloc; long long offset; } QArrayData;   /* Qt 5 */

static HMODULE core, gui, widgets;

static void *sym_in(HMODULE m, const char *name)
{
    void *p = m ? (void *)GetProcAddress(m, name) : NULL;
    if (!p) { t_out("FAIL  missing export "); t_out(name); t_out("\n"); t_failures++; }
    return p;
}

#define FN(var, mod, type, name) __typeof__(type) var = (__typeof__(type))sym_in(mod, name); if (!var) return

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
    QByteArray b;
    qs_utf8(&b, s);
    int n;
    const char *p = ba_data(&b, &n);
    char buf[128];
    int k = 0;
    for (; k < n && k < 127; k++) buf[k] = p[k];
    buf[k] = 0;
    t_out(buf);
    qba_dtor(&b);
    t_out("\"\n");
    if (!ok) t_failures++;
}

/* Qt's messages: to stderr, they are not part of the fixed output */
static int messages;

static void msg_handler(int type, const void *ctx, const QString *msg)
{
    (void)type; (void)ctx;
    messages++;
    QByteArray b;
    qs_utf8(&b, msg);
    int n;
    const char *p = ba_data(&b, &n);
    DWORD w;
    HANDLE err = GetStdHandle(STD_ERROR_HANDLE);
    WriteFile(err, "qt: ", 4, &w, NULL);
    WriteFile(err, p, (DWORD)n, &w, NULL);
    WriteFile(err, "\n", 1, &w, NULL);
    qba_dtor(&b);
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

/* ---------------- the test ---------------- */

typedef void (*process_fn)(int);
static process_fn process_events;

/* runs the event loop until done() or about two seconds pass */
static int pump_until(int (*done)(void))
{
    for (int i = 0; i < 200; i++) {
        process_events(0);
        if (done && done()) return 1;
        Sleep(10);
    }
    return done ? done() : 1;
}

static void *button[32], *edit[32], *top[32];
static unsigned char (*is_checked)(const void *);
static int button_checked(void) { return is_checked(button) != 0; }

static QString *(*edit_text)(const void *, QString *);
static int typed_done(void)
{
    QString s;
    edit_text(edit, &s);
    int ok = qs_equals(&s, "qt ok");
    qs_dtor(&s);
    return ok;
}

static void click(HWND hwnd, int x, int y)
{
    LPARAM at = MAKELPARAM(x, y);
    PostMessageW(hwnd, WM_MOUSEMOVE, 0, at);
    PostMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, at);
    PostMessageW(hwnd, WM_LBUTTONUP, 0, at);
}

static void key(HWND hwnd, UINT vk)
{
    UINT scan = MapVirtualKeyW(vk, 0 /* MAPVK_VK_TO_VSC */);
    PostMessageW(hwnd, WM_KEYDOWN, vk, 1 | (LPARAM)scan << 16);
    PostMessageW(hwnd, WM_KEYUP, vk, 1 | (LPARAM)scan << 16 | 3ul << 30);
}

static void test_widgets(const char *version)
{
    FN(app_ctor, widgets, void (*)(void *, int *, char **, int), "??0QApplication@@QEAA@AEAHPEAPEADH@Z");
    FN(app_dtor, widgets, dtor_fn, "??1QApplication@@UEAA@XZ");
    FN(platform_name, gui, QString *(*)(QString *), "?platformName@QGuiApplication@@SA?AVQString@@XZ");
    FN(widget_ctor, widgets, void (*)(void *, void *, int), "??0QWidget@@QEAA@PEAV0@V?$QFlags@W4WindowType@Qt@@@@@Z");
    FN(widget_dtor, widgets, dtor_fn, "??1QWidget@@UEAA@XZ");
    FN(button_ctor, widgets, void (*)(void *, const QString *, void *), "??0QPushButton@@QEAA@AEBVQString@@PEAVQWidget@@@Z");
    FN(button_dtor, widgets, dtor_fn, "??1QPushButton@@UEAA@XZ");
    FN(edit_ctor, widgets, void (*)(void *, void *), "??0QLineEdit@@QEAA@PEAVQWidget@@@Z");
    FN(edit_dtor, widgets, dtor_fn, "??1QLineEdit@@UEAA@XZ");
    FN(set_title, widgets, void (*)(void *, const QString *), "?setWindowTitle@QWidget@@QEAAXAEBVQString@@@Z");
    FN(resize, widgets, void (*)(void *, int, int), "?resize@QWidget@@QEAAXHH@Z");
    FN(set_geometry, widgets, void (*)(void *, int, int, int, int), "?setGeometry@QWidget@@QEAAXHHHH@Z");
    FN(show, widgets, void (*)(void *), "?show@QWidget@@QEAAXXZ");
    FN(win_id, widgets, unsigned long long (*)(const void *), "?winId@QWidget@@QEBA_KXZ");
    FN(set_focus, widgets, void (*)(void *), "?setFocus@QWidget@@QEAAXXZ");
    FN(has_focus, widgets, unsigned char (*)(const void *), "?hasFocus@QWidget@@QEBA_NXZ");
    FN(set_checkable, widgets, void (*)(void *, unsigned char), "?setCheckable@QAbstractButton@@QEAAX_N@Z");
    is_checked = (__typeof__(is_checked))sym_in(widgets, "?isChecked@QAbstractButton@@QEBA_NXZ");
    edit_text = (__typeof__(edit_text))sym_in(widgets, "?text@QLineEdit@@QEBA?AVQString@@XZ");
    process_events = (process_fn)sym_in(core, "?processEvents@QCoreApplication@@SAXV?$QFlags@W4ProcessEventsFlag@QEventLoop@@@@@Z");
    FN(install_handler, core, void *(*)(void *), "?qInstallMessageHandler@@YAP6AXW4QtMsgType@@AEBVQMessageLogContext@@AEBVQString@@@ZP6AX012@Z@Z");
    if (!is_checked || !edit_text || !process_events) return;

    install_handler((void *)msg_handler);

    static int argc = 1;
    static char arg0[] = "qt_hello";
    static char *argv[] = { arg0, NULL };
    static void *app[16];
    app_ctor(app, &argc, argv, qt_version_number(version));
    t_check(app[0] != NULL, "QApplication constructed (qwindows platform plugin loaded)", 0);

    QString s;
    platform_name(&s);
    check_qs(&s, "windows", "QGuiApplication::platformName");
    qs_dtor(&s);

    widget_ctor(top, NULL, 0);
    qs_from(&s, "WinBridge Qt", -1);
    set_title(top, &s);
    qs_dtor(&s);
    resize(top, 300, 120);

    qs_from(&s, "Toggle", -1);
    button_ctor(button, &s, top);
    qs_dtor(&s);
    set_geometry(button, 10, 10, 120, 30);
    set_checkable(button, 1);

    edit_ctor(edit, top);
    set_geometry(edit, 10, 60, 200, 30);

    show(top);
    pump_until(NULL);

    HWND hwnd = (HWND)(ULONG_PTR)win_id(top);
    t_check(IsWindow(hwnd), "top-level QWidget is a real HWND", 0);
    t_check(IsWindowVisible(hwnd), "the HWND is visible after show()", 0);
    WCHAR text[64];
    int n = GetWindowTextW(hwnd, text, 64);
    static const WCHAR want_title[] = L"WinBridge Qt";
    int ok = n == 12;
    for (int i = 0; ok && i < n; i++) ok = text[i] == want_title[i];
    t_check(ok, "GetWindowText = the window title", (unsigned)n);
    n = GetClassNameW(hwnd, text, 64);
    t_check(n > 3 && text[0] == 'Q' && text[1] == 't' && text[2] == '5', "window class is Qt's (Qt5...QWindow...)", (unsigned)n);
    RECT rc;
    GetClientRect(hwnd, &rc);
    t_check(rc.right == 300 && rc.bottom == 120, "client area 300x120", (unsigned)(rc.right << 16 | rc.bottom));
    t_check(GetParent(hwnd) == NULL, "child widgets are not native (no child HWNDs)", 0);
    t_check(FindWindowExW(hwnd, NULL, NULL, NULL) == NULL, "no child HWND under the top-level", 0);

    /* a click on the button (10,10 120x30) toggles it */
    t_check(!button_checked(), "button starts unchecked", 0);
    click(hwnd, 50, 25);
    t_check(pump_until(button_checked), "mouse click toggles the QPushButton", 0);
    click(hwnd, 50, 25);
    t_check(pump_until(NULL) && !button_checked(), "a second click untoggles it", 0);

    /* keys into the line edit */
    set_focus(edit);
    pump_until(NULL);
    t_check(has_focus(edit), "QLineEdit has the focus", 0);
    static const UINT keys[] = { 'Q', 'T', VK_SPACE, 'O', 'X', VK_BACK, 'K' };
    for (unsigned i = 0; i < sizeof keys / sizeof keys[0]; i++) key(hwnd, keys[i]);
    t_check(pump_until(typed_done), "keys typed into the QLineEdit", 0);
    edit_text(edit, &s);
    check_qs(&s, "qt ok", "QLineEdit::text");
    qs_dtor(&s);

    edit_dtor(edit);
    button_dtor(button);
    widget_dtor(top);
    t_check(!IsWindow(hwnd), "the HWND is gone with the widget", 0);
    app_dtor(app);
    t_check(1, "QApplication destroyed", 0);
}

static int studio_path(WCHAR *path, const WCHAR *leaf)
{
    WCHAR dir[300];
    DWORD n = GetEnvironmentVariableW(L"WBTEST_STUDIO", dir, 300);
    if (!n || n >= 300) return 0;
    /* a Linux path goes through Z:; a Windows one (running on Windows itself) stays */
    int k = 0;
    if (dir[0] == '/') {
        path[k++] = 'Z';
        path[k++] = ':';
    }
    for (DWORD i = 0; i < n; i++) path[k++] = dir[i] == '/' ? '\\' : dir[i];
    for (int i = 0; leaf[i]; i++) path[k++] = leaf[i];
    path[k] = 0;
    return k;
}

void start(void)
{
    WCHAR path[400];
    if (!studio_path(path, L"\\Plugins\\Qt5")) {
        t_out("SKIP  WBTEST_STUDIO not set (no Roblox Studio install)\n");
        ExitProcess(0);
    }
    /* before the CRT starts: ucrtbase copies the environment at its init */
    SetEnvironmentVariableW(L"QT_PLUGIN_PATH", path);

    studio_path(path, L"\\Qt5Widgets.dll");
    widgets = LoadLibraryExW(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    t_check(widgets != NULL, "LoadLibraryEx Qt5Widgets.dll (with Qt5Gui, Qt5Core)", GetLastError());
    if (!widgets) ExitProcess(1);
    core = GetModuleHandleW(L"Qt5Core.dll");
    gui = GetModuleHandleW(L"Qt5Gui.dll");
    t_check(core && gui, "Qt5Core and Qt5Gui loaded with it", 0);
    if (!core || !gui) ExitProcess(1);

    const char *(*version)(void) = (const char *(*)(void))sym_in(core, "qVersion");
    qs_from = (fromUtf8_fn)sym_in(core, "?fromUtf8@QString@@SA?AV1@PEBDH@Z");
    qs_utf8 = (toUtf8_fn)sym_in(core, "?toUtf8_helper@QString@@CA?AVQByteArray@@AEBV1@@Z");
    qs_dtor = (dtor_fn)sym_in(core, "??1QString@@QEAA@XZ");
    qba_dtor = (dtor_fn)sym_in(core, "??1QByteArray@@QEAA@XZ");
    if (!version || !qs_from || !qs_utf8 || !qs_dtor || !qba_dtor) ExitProcess(1);

    test_widgets(version());

    t_out(t_failures ? "qt_hello: FAILED\n" : "qt_hello: all passed\n");
    ExitProcess(t_failures ? 1 : 0);
}
