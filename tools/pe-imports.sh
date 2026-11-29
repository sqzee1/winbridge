#!/bin/sh
# pe-imports.sh file.exe|file.dll... - list imports as "dll:function", sorted.
# Useful to see which exports a program needs from WinBridge's DLLs.
for f in "$@"; do
    x86_64-w64-mingw32-objdump -p "$f" | awk '
        /DLL Name:/ { dll = tolower($3) }
        /^\t[0-9a-f]+\t +[0-9]+ / { print dll ":" $3 }'
done | sort -u
