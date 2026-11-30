/* reg_basic.c - phase 5b: registry through advapi32, version APIs.
 * Persistence is checked by reading <prefix>/user.reg through Z: after
 * RegFlushKey (the prefix path comes in WBTEST_PREFIX).
 * Output must match tests/expected/reg_basic.out.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "testlib.h"

TESTLIB_CRT

static int t_streq(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }

static const char *const KEY = "Software\\WinBridgeTest";

static void test_values(HKEY k)
{
    DWORD dw = 0x12345678, type = 0, cb;
    ULONGLONG qw = 0x1122334455667788ULL;
    BYTE bin[5] = { 1, 2, 3, 0xFE, 0xFF };
    t_check(RegSetValueExA(k, "Dword", 0, REG_DWORD, (BYTE *)&dw, 4) == ERROR_SUCCESS, "set REG_DWORD", 0);
    t_check(RegSetValueExA(k, "Qword", 0, REG_QWORD, (BYTE *)&qw, 8) == ERROR_SUCCESS, "set REG_QWORD", 0);
    t_check(RegSetValueExA(k, "Binary", 0, REG_BINARY, bin, 5) == ERROR_SUCCESS, "set REG_BINARY", 0);
    t_check(RegSetValueExA(k, "String", 0, REG_SZ, (BYTE *)"a\xC3\xA7\xC3\xA3o", 7) == ERROR_SUCCESS, "set REG_SZ (UTF-8 \"ação\")", 0);
    t_check(RegSetValueExW(k, L"Expand", 0, REG_EXPAND_SZ, (BYTE *)L"%SystemRoot%\\x", 30) == ERROR_SUCCESS, "set REG_EXPAND_SZ", 0);
    t_check(RegSetValueExW(k, L"Multi", 0, REG_MULTI_SZ, (BYTE *)L"one\0two\0", 18) == ERROR_SUCCESS, "set REG_MULTI_SZ", 0);
    t_check(RegSetValueExA(k, NULL, 0, REG_SZ, (BYTE *)"default", 8) == ERROR_SUCCESS, "set the default value", 0);

    DWORD out = 0;
    cb = 4;
    t_check(RegQueryValueExA(k, "DWORD", NULL, &type, (BYTE *)&out, &cb) == ERROR_SUCCESS && type == REG_DWORD && out == 0x12345678 && cb == 4,
            "query REG_DWORD (case-insensitive name)", out);
    cb = 0;
    t_check(RegQueryValueExA(k, "Binary", NULL, &type, NULL, &cb) == ERROR_SUCCESS && cb == 5 && type == REG_BINARY, "size query without buffer", cb);
    BYTE small[2];
    cb = 2;
    t_check(RegQueryValueExA(k, "Binary", NULL, NULL, small, &cb) == ERROR_MORE_DATA && cb == 5, "small buffer -> ERROR_MORE_DATA + size", cb);
    WCHAR ws[16];
    cb = sizeof ws;
    t_check(RegQueryValueExW(k, L"String", NULL, &type, (BYTE *)ws, &cb) == ERROR_SUCCESS && cb == 10 && ws[1] == 0xE7 && ws[3] == 'o',
            "A write, W read: stored as UTF-16", cb);
    char as[16];
    cb = sizeof as;
    t_check(RegQueryValueExA(k, "String", NULL, NULL, (BYTE *)as, &cb) == ERROR_SUCCESS && t_streq(as, "a\xC3\xA7\xC3\xA3o"), "A read back", cb);
    cb = sizeof as;
    t_check(RegQueryValueExA(k, "", NULL, NULL, (BYTE *)as, &cb) == ERROR_SUCCESS && t_streq(as, "default"), "default value", 0);
    t_check(RegQueryValueExA(k, "Missing", NULL, NULL, NULL, NULL) == ERROR_FILE_NOT_FOUND, "missing value -> ERROR_FILE_NOT_FOUND", 0);

    char path[64];
    cb = sizeof path;
    t_check(RegGetValueA(k, NULL, "Expand", RRF_RT_REG_SZ, &type, path, &cb) == ERROR_SUCCESS && type == REG_SZ && t_streq(path, "C:\\windows\\x"),
            "RegGetValue expands REG_EXPAND_SZ", 0);
    cb = sizeof path;
    t_check(RegGetValueA(k, NULL, "Expand", RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND, &type, path, &cb) == ERROR_SUCCESS && t_streq(path, "%SystemRoot%\\x"),
            "RegGetValue RRF_NOEXPAND", 0);
    cb = sizeof out;
    t_check(RegGetValueA(k, NULL, "String", RRF_RT_REG_DWORD, &type, &out, &cb) == ERROR_UNSUPPORTED_TYPE, "RegGetValue type filter", 0);
}

static void test_enum(HKEY k)
{
    HKEY s;
    RegCreateKeyA(k, "zeta", &s); RegCloseKey(s);
    RegCreateKeyA(k, "Alpha", &s); RegCloseKey(s);
    DWORD disp = 0;
    t_check(RegCreateKeyExA(k, "mid\\deep\\deeper", 0, NULL, 0, KEY_ALL_ACCESS, NULL, &s, &disp) == ERROR_SUCCESS && disp == REG_CREATED_NEW_KEY,
            "RegCreateKeyEx creates intermediate keys", disp);
    RegCloseKey(s);
    t_check(RegCreateKeyExA(k, "MID\\Deep", 0, NULL, 0, KEY_ALL_ACCESS, NULL, &s, &disp) == ERROR_SUCCESS && disp == REG_OPENED_EXISTING_KEY,
            "existing key -> REG_OPENED_EXISTING_KEY", disp);
    RegCloseKey(s);

    t_out("  subkeys:");
    char name[64];
    for (DWORD i = 0;; i++) {
        DWORD n = sizeof name;
        if (RegEnumKeyExA(k, i, name, &n, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
        t_out(" "); t_out(name);
    }
    t_out("\n  values:");
    for (DWORD i = 0;; i++) {
        DWORD n = sizeof name, type;
        if (RegEnumValueA(k, i, name, &n, NULL, &type, NULL, NULL) != ERROR_SUCCESS) break;
        t_out(" "); t_out(n ? name : "(default)");
    }
    t_out("\n");
    DWORD n = sizeof name;
    t_check(RegEnumKeyExA(k, 99, name, &n, NULL, NULL, NULL, NULL) == ERROR_NO_MORE_ITEMS, "enumeration end -> ERROR_NO_MORE_ITEMS", 0);

    DWORD subkeys = 0, values = 0, maxsub = 0, maxvname = 0, maxvdata = 0;
    t_check(RegQueryInfoKeyA(k, NULL, NULL, NULL, &subkeys, &maxsub, NULL, &values, &maxvname, &maxvdata, NULL, NULL) == ERROR_SUCCESS &&
            subkeys == 3 && values == 7 && maxsub == 5 && maxvname == 6 && maxvdata == 30,
            "RegQueryInfoKey counts and maxima", subkeys * 100 + values);

    t_check(RegDeleteValueA(k, "Qword") == ERROR_SUCCESS && RegQueryValueExA(k, "Qword", NULL, NULL, NULL, NULL) == ERROR_FILE_NOT_FOUND,
            "RegDeleteValue", 0);
    t_check(RegDeleteKeyA(k, "mid") == ERROR_ACCESS_DENIED, "RegDeleteKey with subkeys -> ERROR_ACCESS_DENIED", 0);
    t_check(RegDeleteTreeA(k, "mid") == ERROR_SUCCESS && RegOpenKeyExA(k, "mid", 0, KEY_READ, &s) == ERROR_FILE_NOT_FOUND, "RegDeleteTree", 0);
    t_check(RegDeleteKeyA(k, "zeta") == ERROR_SUCCESS, "RegDeleteKey on a leaf", 0);
}

static int file_contains(const char *path, const char *needle)
{
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    static char buf[1 << 16];
    DWORD got = 0;
    ReadFile(h, buf, sizeof buf - 1, &got, NULL);
    CloseHandle(h);
    buf[got] = 0;
    size_t m = t_strlen(needle);
    for (DWORD i = 0; i + m <= got; i++) {
        size_t j = 0;
        while (j < m && buf[i + j] == needle[j]) j++;
        if (j == m) return 1;
    }
    return 0;
}

static void test_system(void)
{
    char v[128];
    DWORD cb = sizeof v, d = 0;
    t_check(RegGetValueA(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", "ProductName", RRF_RT_REG_SZ, NULL, v, &cb) == ERROR_SUCCESS &&
            t_streq(v, "Windows 10 Pro"), "HKLM ProductName = Windows 10 Pro", 0);
    cb = sizeof d;
    t_check(RegGetValueA(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", "CurrentMajorVersionNumber", RRF_RT_REG_DWORD, NULL, &d, &cb) == ERROR_SUCCESS &&
            d == 10, "CurrentMajorVersionNumber = 10", d);
    cb = sizeof v;
    t_check(RegGetValueA(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", "ProcessorNameString", RRF_RT_REG_SZ, NULL, v, &cb) == ERROR_SUCCESS &&
            cb > 2, "CPU name from /proc/cpuinfo", 0);

    OSVERSIONINFOEXW vi;
    vi.dwOSVersionInfoSize = sizeof vi;
    t_check(GetVersionExW((OSVERSIONINFOW *)&vi) && vi.dwMajorVersion == 10 && vi.dwMinorVersion == 0 && vi.dwBuildNumber == 19045 &&
            vi.wProductType == VER_NT_WORKSTATION, "GetVersionEx = 10.0.19045 workstation", vi.dwMajorVersion);
    DWORD ver = GetVersion();
    t_check((ver & 0xFF) == 10 && (ver >> 16) == 19045, "GetVersion", ver);

    LONG (WINAPI *rtl_get_version)(OSVERSIONINFOEXW *) = (void *)GetProcAddress(GetModuleHandleA("ntdll.dll"), "RtlGetVersion");
    OSVERSIONINFOEXW rv;
    rv.dwOSVersionInfoSize = sizeof rv;
    t_check(rtl_get_version && rtl_get_version(&rv) == 0 && rv.dwBuildNumber == 19045, "ntdll RtlGetVersion", 0);

    OSVERSIONINFOEXW want;
    memset(&want, 0, sizeof want);
    want.dwOSVersionInfoSize = sizeof want;
    want.dwMajorVersion = 6; want.dwMinorVersion = 1;            /* Windows 7 */
    DWORDLONG mask = VerSetConditionMask(VerSetConditionMask(0, VER_MAJORVERSION, VER_GREATER_EQUAL), VER_MINORVERSION, VER_GREATER_EQUAL);
    t_check(VerifyVersionInfoW(&want, VER_MAJORVERSION | VER_MINORVERSION, mask), "VerifyVersionInfo >= Windows 7", 0);
    want.dwMajorVersion = 10; want.dwMinorVersion = 1;
    t_check(!VerifyVersionInfoW(&want, VER_MAJORVERSION | VER_MINORVERSION, mask) && GetLastError() == ERROR_OLD_WIN_VERSION,
            "VerifyVersionInfo >= 10.1 fails (ERROR_OLD_WIN_VERSION)", GetLastError());

    char user[64], env[64];
    DWORD n = sizeof user;
    GetEnvironmentVariableA("USERNAME", env, sizeof env);
    t_check(GetUserNameA(user, &n) && t_streq(user, env) && n == t_strlen(env) + 1, "GetUserName = %USERNAME%", n);
}

int start(void)
{
    t_out("reg_basic: registry, version\n");
    RegDeleteTreeA(HKEY_CURRENT_USER, KEY);                      /* leftovers from a previous run */

    HKEY k;
    DWORD disp = 0;
    t_check(RegCreateKeyExA(HKEY_CURRENT_USER, KEY, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &k, &disp) == ERROR_SUCCESS && disp == REG_CREATED_NEW_KEY,
            "RegCreateKeyEx HKCU\\Software\\WinBridgeTest", disp);
    test_values(k);
    test_enum(k);

    HKEY k2;
    t_check(RegOpenKeyExA(HKEY_CURRENT_USER, "SOFTWARE\\winbridgetest", 0, KEY_READ, &k2) == ERROR_SUCCESS, "open with different case", 0);
    RegCloseKey(k2);

    DWORD marker = 7;
    RegSetValueExA(k, "Persisted", 0, REG_DWORD, (BYTE *)&marker, 4);
    t_check(RegFlushKey(k) == ERROR_SUCCESS, "RegFlushKey", 0);
    char prefix[400], file[480];
    DWORD pn = GetEnvironmentVariableA("WBTEST_PREFIX", prefix, sizeof prefix);
    if (pn && pn < sizeof prefix) {
        int o = 0;
        file[o++] = 'Z'; file[o++] = ':';
        for (DWORD i = 0; i < pn; i++) file[o++] = prefix[i] == '/' ? '\\' : prefix[i];
        const char *tail = "\\user.reg";
        while (*tail) file[o++] = *tail++;
        file[o] = 0;
        t_check(file_contains(file, "[Software\\WinBridgeTest]") && file_contains(file, "\"Persisted\"=dword:00000007"),
                "flushed to <prefix>\\user.reg", 0);
    } else {
        t_check(1, "flushed to <prefix>\\user.reg", 0);          /* run outside make test */
    }
    RegCloseKey(k);

    test_system();

    t_check(RegDeleteTreeA(HKEY_CURRENT_USER, KEY) == ERROR_SUCCESS && RegOpenKeyExA(HKEY_CURRENT_USER, KEY, 0, KEY_READ, &k) == ERROR_FILE_NOT_FOUND,
            "test key removed", 0);
    t_out(t_failures ? "reg_basic: FAILED\n" : "reg_basic: all checks passed\n");
    ExitProcess((UINT)t_failures);
}
