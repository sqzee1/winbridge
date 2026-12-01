/* reg.c - WinBridge's reg.exe, a Windows program.
 *
 *   reg add    KEY [/v name | /ve] [/t type] [/d data] [/f]
 *   reg query  KEY [/v name | /ve]
 *   reg delete KEY [/v name | /ve] [/f]
 *
 * KEY starts with HKLM, HKCU, HKCR, HKU or their long names. Types:
 * REG_SZ (default), REG_EXPAND_SZ, REG_DWORD. "query" without /v lists the
 * values and subkeys of KEY; "delete" without /v removes KEY and its tree.
 * Exit code 0 on success, 1 on failure, like the real one. Not yet:
 * /s, /reg:32|64, REG_MULTI_SZ, REG_BINARY, REG_QWORD, import/export.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <windows.h>

static void out(const wchar_t *s)
{
    char buf[8192];
    int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, buf, sizeof buf, NULL, NULL);
    if (n > 1) fwrite(buf, 1, (size_t)n - 1, stdout);
}

static int fail(const wchar_t *msg)
{
    char buf[1024];
    WideCharToMultiByte(CP_UTF8, 0, msg, -1, buf, sizeof buf, NULL, NULL);
    fprintf(stderr, "ERROR: %s\n", buf);
    return 1;
}

/* "HKCU\Software\X" -> HKEY_CURRENT_USER, "Software\X" */
static HKEY split_key(const wchar_t *full, const wchar_t **sub, const wchar_t **longname)
{
    static const struct { const wchar_t *name, *full; HKEY root; } roots[] = {
        { L"HKLM", L"HKEY_LOCAL_MACHINE", HKEY_LOCAL_MACHINE }, { L"HKEY_LOCAL_MACHINE", L"HKEY_LOCAL_MACHINE", HKEY_LOCAL_MACHINE },
        { L"HKCU", L"HKEY_CURRENT_USER", HKEY_CURRENT_USER },   { L"HKEY_CURRENT_USER", L"HKEY_CURRENT_USER", HKEY_CURRENT_USER },
        { L"HKCR", L"HKEY_CLASSES_ROOT", HKEY_CLASSES_ROOT },   { L"HKEY_CLASSES_ROOT", L"HKEY_CLASSES_ROOT", HKEY_CLASSES_ROOT },
        { L"HKU", L"HKEY_USERS", HKEY_USERS },                  { L"HKEY_USERS", L"HKEY_USERS", HKEY_USERS },
    };
    for (size_t i = 0; i < sizeof roots / sizeof *roots; i++) {
        size_t n = wcslen(roots[i].name);
        if (!_wcsnicmp(full, roots[i].name, n) && (full[n] == '\\' || !full[n])) {
            *sub = full[n] ? full + n + 1 : full + n;
            *longname = roots[i].full;
            return roots[i].root;
        }
    }
    return NULL;
}

static const wchar_t *type_name(DWORD t)
{
    switch (t) {
    case REG_SZ: return L"REG_SZ";
    case REG_EXPAND_SZ: return L"REG_EXPAND_SZ";
    case REG_DWORD: return L"REG_DWORD";
    case REG_MULTI_SZ: return L"REG_MULTI_SZ";
    case REG_QWORD: return L"REG_QWORD";
    case REG_BINARY: return L"REG_BINARY";
    default: return L"REG_NONE";
    }
}

static void print_value(const wchar_t *name, DWORD type, const BYTE *data, DWORD size)
{
    wchar_t line[8192];
    const wchar_t *shown = name && *name ? name : L"(Default)";
    if (type == REG_SZ || type == REG_EXPAND_SZ)
        swprintf(line, 8192, L"    %ls    %ls    %.*ls\n", shown, type_name(type), (int)(size / 2), (const wchar_t *)data);
    else if (type == REG_DWORD && size >= 4)
        swprintf(line, 8192, L"    %ls    %ls    0x%lx\n", shown, type_name(type), (unsigned long)*(const DWORD *)data);
    else
        swprintf(line, 8192, L"    %ls    %ls\n", shown, type_name(type));
    out(line);
}

int wmain(int argc, wchar_t **argv)
{
    if (argc < 3) return fail(L"Invalid syntax.");
    const wchar_t *op = argv[1], *key = argv[2], *vname = NULL, *type = L"REG_SZ", *data = L"";
    int ve = 0;
    for (int i = 3; i < argc; i++) {
        if (!_wcsicmp(argv[i], L"/v") && i + 1 < argc) vname = argv[++i];
        else if (!_wcsicmp(argv[i], L"/ve")) ve = 1;
        else if (!_wcsicmp(argv[i], L"/t") && i + 1 < argc) type = argv[++i];
        else if (!_wcsicmp(argv[i], L"/d") && i + 1 < argc) data = argv[++i];
        else if (!_wcsicmp(argv[i], L"/f")) {}
        else return fail(L"Invalid syntax.");
    }
    if (ve) vname = L"";
    const wchar_t *sub, *rootname;
    HKEY root = split_key(key, &sub, &rootname);
    if (!root) return fail(L"Invalid key name.");
    wchar_t shown[4096];
    swprintf(shown, 4096, L"%ls%ls%ls", rootname, *sub ? L"\\" : L"", sub);

    HKEY k;
    LONG r;
    if (!_wcsicmp(op, L"add")) {
        r = RegCreateKeyExW(root, sub, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &k, NULL);
        if (r) return fail(L"Access is denied.");
        if (vname) {
            if (!_wcsicmp(type, L"REG_SZ") || !_wcsicmp(type, L"REG_EXPAND_SZ"))
                r = RegSetValueExW(k, vname, 0, _wcsicmp(type, L"REG_SZ") ? REG_EXPAND_SZ : REG_SZ, (const BYTE *)data,
                                   (DWORD)(wcslen(data) + 1) * sizeof(wchar_t));
            else if (!_wcsicmp(type, L"REG_DWORD")) {
                DWORD v = (DWORD)wcstoul(data, NULL, 0);
                r = RegSetValueExW(k, vname, 0, REG_DWORD, (const BYTE *)&v, sizeof v);
            } else { RegCloseKey(k); return fail(L"Invalid type."); }
        }
        RegCloseKey(k);
        if (r) return fail(L"Access is denied.");
        out(L"The operation completed successfully.\n");
        return 0;
    }
    if (!_wcsicmp(op, L"delete")) {
        if (vname) {
            if (RegOpenKeyExW(root, sub, 0, KEY_SET_VALUE, &k)) return fail(L"The system was unable to find the specified registry key or value.");
            r = RegDeleteValueW(k, vname);
            RegCloseKey(k);
        } else
            r = RegDeleteTreeW(root, sub);
        if (r) return fail(L"The system was unable to find the specified registry key or value.");
        out(L"The operation completed successfully.\n");
        return 0;
    }
    if (!_wcsicmp(op, L"query")) {
        if (RegOpenKeyExW(root, sub, 0, KEY_READ, &k)) return fail(L"The system was unable to find the specified registry key or value.");
        out(L"\n");
        out(shown);
        out(L"\n");
        static BYTE buf[65536];
        if (vname) {
            DWORD t, size = sizeof buf;
            r = RegQueryValueExW(k, vname, NULL, &t, buf, &size);
            if (r) { RegCloseKey(k); return fail(L"The system was unable to find the specified registry key or value."); }
            print_value(vname, t, buf, size);
            out(L"\n");
        } else {
            wchar_t name[16384];
            for (DWORD i = 0;; i++) {
                DWORD nlen = 16384, t, size = sizeof buf;
                if (RegEnumValueW(k, i, name, &nlen, NULL, &t, buf, &size)) break;
                print_value(name, t, buf, size);
            }
            out(L"\n");
            for (DWORD i = 0;; i++) {
                DWORD nlen = 16384;
                if (RegEnumKeyExW(k, i, name, &nlen, NULL, NULL, NULL, NULL)) break;
                out(shown);
                out(L"\\");
                out(name);
                out(L"\n");
            }
        }
        RegCloseKey(k);
        return 0;
    }
    return fail(L"Invalid syntax.");
}
