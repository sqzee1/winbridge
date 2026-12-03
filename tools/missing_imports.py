#!/usr/bin/env python3
"""missing_imports.py - which imports of a Windows program WinBridge does not export yet.

usage: missing_imports.py [-l] [-d] [--defs DIR] FILE...

FILE is an .exe or .dll. DLLs found next to an importer (the application's
own copies, like Qt or the MSVC CRT) are followed recursively instead of
being checked, as the loader would load them from there. The directories
of the FILEs given are searched too (the application directory, for
plugins loaded from a subdirectory). Everything else
is checked against the exports in DIR/*/*.def (default: dlls/).
api-ms-win-crt-* maps to ucrtbase.dll and other api-ms-win-* to
kernel32.dll, as the ntdll loader does.

  -l   list the missing functions, not only the counts
  -d   also check delay-load imports (resolved on first call, not at load)
"""
import glob
import os
import struct
import sys


def rva_to_off(sections, rva):
    for va, vsize, raw, rsize in sections:
        if va <= rva < va + max(vsize, rsize):
            return rva - va + raw
    return None


def cstr(data, off):
    end = data.index(b"\0", off)
    return data[off:end].decode("latin-1")


def pe_imports(path, delay):
    """Return [(dll_lower, name_or_#ord, is_delay)]."""
    data = open(path, "rb").read()
    if data[:2] != b"MZ":
        raise ValueError("not a PE file")
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    nsect = struct.unpack_from("<H", data, pe + 6)[0]
    optsize = struct.unpack_from("<H", data, pe + 20)[0]
    opt = pe + 24
    if struct.unpack_from("<H", data, opt)[0] != 0x20B:
        raise ValueError("not a PE32+ (x64) file")
    dirs = opt + 112
    sections = []
    for i in range(nsect):
        s = opt + optsize + i * 40
        vsize, va, rsize, raw = struct.unpack_from("<IIII", data, s + 8)
        sections.append((va, vsize, raw, rsize))

    def thunks(rva):
        out = []
        off = rva_to_off(sections, rva)
        while off is not None:
            v = struct.unpack_from("<Q", data, off)[0]
            if not v:
                break
            if v & (1 << 63):
                out.append("#%d" % (v & 0xFFFF))
            else:
                out.append(cstr(data, rva_to_off(sections, v & 0x7FFFFFFF) + 2))
            off += 8
        return out

    res = []
    rva, size = struct.unpack_from("<II", data, dirs + 1 * 8)
    off = rva_to_off(sections, rva) if rva and size else None
    while off is not None:
        olt, _, _, name, iat = struct.unpack_from("<IIIII", data, off)
        if not name and not iat:
            break
        dll = cstr(data, rva_to_off(sections, name)).lower()
        res += [(dll, f, False) for f in thunks(olt or iat)]
        off += 20
    if delay:
        rva, size = struct.unpack_from("<II", data, dirs + 13 * 8)
        off = rva_to_off(sections, rva) if rva and size else None
        while off is not None:
            attrs, name, _, _, names = struct.unpack_from("<IIIII", data, off)
            if not name:
                break
            dll = cstr(data, rva_to_off(sections, name)).lower()
            res += [(dll, f, True) for f in thunks(names)]
            off += 32
    return res


def load_defs(root):
    have = {}
    paths = glob.glob(os.path.join(root, "*", "*.def"))
    # the Nt*/Zw* stubs come from spec/ntsvc.spec, not dlls/ntdll/ntdll.def
    gendir = os.path.join(os.path.dirname(os.path.abspath(root)), "build", "gen")
    gen = os.path.join(gendir, "ntdll_services.def")
    # generated export lists: Nt*/Zw* stubs, GL and Vulkan entry points
    generated = {gen: "ntdll.dll",
                 os.path.join(gendir, "opengl32_gl.def"): "opengl32.dll",
                 os.path.join(gendir, "vulkan-1_vk.def"): "vulkan-1.dll"}
    paths += [g for g in generated if os.path.exists(g)]
    for d in paths:
        dll = generated.get(d)
        names = set()
        for line in open(d):
            w = line.split(";")[0].split()
            if not w:
                continue
            if w[0] == "LIBRARY":
                dll = w[1].lower()
                continue
            if w[0] == "EXPORTS":
                continue
            names.add(w[0].split("=")[0].split("@")[0])
            if len(w) > 1 and w[1].startswith("@"):
                names.add("#" + w[1][1:])
        dll = dll or os.path.basename(d)[:-4].lower() + ".dll"
        if not dll.endswith((".dll", ".exe")):
            dll += ".dll"
        have.setdefault(dll, set()).update(names)
    return have


def apiset(dll):
    # same table as normalize() in dlls/ntdll/ldr.c
    for prefix, target in (
        ("api-ms-win-crt-", "ucrtbase.dll"),
        ("kernelbase.dll", "kernel32.dll"),
        ("api-ms-win-core-winrt-", "combase.dll"),
        ("api-ms-win-downlevel-shell32-", "shell32.dll"),
        ("api-ms-win-downlevel-user32-", "user32.dll"),
        ("api-ms-win-downlevel-advapi32-", "advapi32.dll"),
        ("api-ms-win-downlevel-ole32-", "ole32.dll"),
        ("api-ms-win-downlevel-shlwapi-", "shlwapi.dll"),
        ("api-ms-win-downlevel-version-", "version.dll"),
        ("api-ms-win-core-com-", "combase.dll"),
        ("api-ms-win-core-registry-", "advapi32.dll"),
        ("api-ms-win-core-version-", "version.dll"),
        ("api-ms-win-core-shlwapi-", "shlwapi.dll"),
        ("api-ms-win-core-string-l2-", "user32.dll"),
        ("api-ms-win-shcore-obsolete-", "shell32.dll"),
        ("api-ms-win-shcore-", "shcore.dll"),
        ("api-ms-win-shell-", "shell32.dll"),
        ("api-ms-win-power-", "powrprof.dll"),
        ("api-ms-win-service-", "advapi32.dll"),
        ("api-ms-win-security-", "advapi32.dll"),
        ("api-ms-win-eventing-", "advapi32.dll"),
        ("api-ms-win-ntuser-", "user32.dll"),
        ("api-ms-win-rtcore-ntuser-", "user32.dll"),
        ("ext-ms-win-ntuser-", "user32.dll"),
        ("ext-ms-win-uiacore-", "uiautomationcore.dll"),
    ):
        if dll.startswith(prefix):
            return target
    if dll.startswith(("api-ms-win-", "ext-ms-win-")):
        return "kernel32.dll"
    return dll


def main(argv):
    listing = delay = False
    defs = "dlls"
    files = []
    it = iter(argv)
    for a in it:
        if a == "-l":
            listing = True
        elif a == "-d":
            delay = True
        elif a == "--defs":
            defs = next(it)
        elif a in ("-h", "--help"):
            print(__doc__)
            return 0
        else:
            files.append(a)
    if not files:
        print(__doc__, file=sys.stderr)
        return 2

    have = load_defs(defs)
    missing = {}
    seen = set()
    todo = [os.path.abspath(f) for f in files]
    appdirs = []
    for f in todo:
        if os.path.dirname(f) not in appdirs:
            appdirs.append(os.path.dirname(f))
    while todo:
        path = todo.pop()
        if path.lower() in seen:
            continue
        seen.add(path.lower())
        local = {}
        for d in [os.path.dirname(path)] + appdirs:
            for n in os.listdir(d):
                local.setdefault(n.lower(), os.path.join(d, n))
        for dll, fn, is_delay in pe_imports(path, delay):
            target = dll if dll in local and not dll.startswith("api-ms-win-") else apiset(dll)
            if target in local:
                todo.append(local[target])
                continue
            if fn not in have.get(target, ()):
                missing.setdefault(target, {})[fn] = missing.get(target, {}).get(fn, True) and is_delay

    total = 0
    for dll in sorted(missing):
        names = missing[dll]
        total += len(names)
        tag = "" if dll in have else "  (no such DLL yet)"
        lazy = sum(1 for v in names.values() if v)
        print("%-20s %4d%s%s" % (dll, len(names), " (%d delay-load only)" % lazy if lazy else "", tag))
        if listing:
            for fn in sorted(names):
                print("    " + fn + ("  [delay]" if names[fn] else ""))
    print("%d missing in %d DLLs; %d PE files scanned" % (total, len(missing), len(seen)))
    return 1 if total else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
