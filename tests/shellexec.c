/* shellexec.c - phase 9: ShellExecute. Runs itself as a program, through a
 * URL protocol registered under HKEY_CLASSES_ROOT (the way roblox-studio:
 * links reach Studio), and checks the failures for a missing file and an
 * unknown scheme. Output must match tests/expected/shellexec.out.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "testlib.h"
#include <shellapi.h>

TESTLIB_CRT

static WCHAR self[300];

static const WCHAR *args(void)
{
    const WCHAR *cl = GetCommandLineW();
    if (*cl == '"') { cl++; while (*cl && *cl != '"') cl++; if (*cl) cl++; }
    else while (*cl && *cl != ' ') cl++;
    while (*cl == ' ') cl++;
    return cl;
}

static DWORD run_ex(const WCHAR *file, const WCHAR *params)
{
    SHELLEXECUTEINFOW se;
    memset(&se, 0, sizeof se);
    se.cbSize = sizeof se;
    se.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
    se.lpFile = file;
    se.lpParameters = params;
    se.nShow = SW_HIDE;
    if (!ShellExecuteExW(&se) || !se.hProcess) return 0xFFFFFFFF;
    WaitForSingleObject(se.hProcess, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(se.hProcess, &code);
    CloseHandle(se.hProcess);
    return code;
}

void start(void)
{
    GetModuleFileNameW(NULL, self, 300);
    const WCHAR *a = args();
    if (!lstrcmpW(a, L"child one")) ExitProcess(5);
    if (!lstrcmpW(a, L"proto wbtest-proto:hello/world")) ExitProcess(6);
    if (a[0]) ExitProcess(99);

    t_check(run_ex(self, L"child one") == 5, "ShellExecuteEx runs a program with parameters", 0);

    HKEY k;
    LONG r = RegCreateKeyExW(HKEY_CLASSES_ROOT, L"wbtest-proto", 0, NULL, 0, KEY_ALL_ACCESS, NULL, &k, NULL);
    t_check(r == ERROR_SUCCESS, "register a URL protocol", (unsigned long long)r);
    RegSetValueExW(k, L"URL Protocol", 0, REG_SZ, (const BYTE *)L"", 2);
    RegCloseKey(k);
    WCHAR cmd[400];
    lstrcpyW(cmd, L"\"");
    lstrcatW(cmd, self);
    lstrcatW(cmd, L"\" proto %1");
    r = RegCreateKeyExW(HKEY_CLASSES_ROOT, L"wbtest-proto\\shell\\open\\command", 0, NULL, 0, KEY_ALL_ACCESS, NULL, &k, NULL);
    RegSetValueExW(k, NULL, 0, REG_SZ, (const BYTE *)cmd, (DWORD)(lstrlenW(cmd) + 1) * 2);
    RegCloseKey(k);
    t_check(run_ex(L"wbtest-proto:hello/world", NULL) == 6, "the protocol handler gets the URL as %1", 0);
    RegDeleteTreeW(HKEY_CLASSES_ROOT, L"wbtest-proto");

    HINSTANCE h = ShellExecuteW(NULL, L"open", L"C:\\wb-no-such-file.wbx", NULL, NULL, SW_HIDE);
    t_check((INT_PTR)h == SE_ERR_FNF, "a missing file: SE_ERR_FNF", (unsigned long long)(INT_PTR)h);

    SHELLEXECUTEINFOW se;
    memset(&se, 0, sizeof se);
    se.cbSize = sizeof se;
    se.fMask = SEE_MASK_FLAG_NO_UI;
    se.lpFile = L"wb-unknown-scheme:x";
    BOOL ok = ShellExecuteExW(&se);
    t_check(!ok && (INT_PTR)se.hInstApp == SE_ERR_NOASSOC, "an unknown scheme: SE_ERR_NOASSOC", (unsigned long long)(INT_PTR)se.hInstApp);

    t_out(t_failures ? "shellexec: FAILED\n" : "shellexec: all passed\n");
    ExitProcess(t_failures != 0);
}
