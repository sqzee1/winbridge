#!/bin/sh
# register-url-protocol.sh - make "scheme:" links open a Windows program
# running under WinBridge, the way its installer would on Windows.
#
#   tools/register-url-protocol.sh [--no-xdg] SCHEME PROGRAM.exe [SCHEME...]
#
# 1. In the prefix ($WB_PREFIX, default ~/.winbridge):
#    HKCU\Software\Classes\SCHEME with "URL Protocol" and
#    shell\open\command = "PROGRAM.exe" "%1" (written with reg.exe).
# 2. On the host (unless --no-xdg): a desktop entry for
#    x-scheme-handler/SCHEME that runs `winbridge cmd.exe /c start "" URL`,
#    so a browser that finishes a sign-in hands the URL to the prefix, where
#    ShellExecute finds the handler from step 1.
#
# Example (Roblox Studio's sign-in callback):
#   tools/register-url-protocol.sh roblox-studio-auth ~/Studio/RobloxStudioBeta.exe roblox-studio
#
# SPDX-License-Identifier: LGPL-2.1-or-later
set -eu

xdg=1
if [ "${1:-}" = "--no-xdg" ]; then xdg=0; shift; fi
[ $# -ge 2 ] || { echo "usage: $0 [--no-xdg] SCHEME PROGRAM.exe [SCHEME...]" >&2; exit 2; }
scheme=$1; prog=$2; shift 2

here=$(cd "$(dirname "$0")/.." && pwd)
wb=${WINBRIDGE:-$here/build/winbridge}
winlib=$(dirname "$wb")/lib/x86_64-windows
prefix=${WB_PREFIX:-$HOME/.winbridge}
[ -x "$wb" ] || { echo "$0: $wb not found (build first or set WINBRIDGE)" >&2; exit 1; }
[ -f "$prog" ] || { echo "$0: $prog not found" >&2; exit 1; }

prog=$(cd "$(dirname "$prog")" && pwd)/$(basename "$prog")
# Windows path of the program: everything is reachable through Z: (/)
winprog="Z:$(printf '%s' "$prog" | tr '/' '\\')"

for s in "$scheme" "$@"; do
    case $s in *[!A-Za-z0-9+.-]*|"") echo "$0: bad scheme '$s'" >&2; exit 1;; esac
    key="HKCU\\Software\\Classes\\$s"
    WB_PREFIX=$prefix WB_NO_DISPLAY=1 "$wb" "$winlib/reg.exe" add "$key" /ve /d "URL:$s" /f >/dev/null
    WB_PREFIX=$prefix WB_NO_DISPLAY=1 "$wb" "$winlib/reg.exe" add "$key" /v "URL Protocol" /d "" /f >/dev/null
    WB_PREFIX=$prefix WB_NO_DISPLAY=1 "$wb" "$winlib/reg.exe" add "$key\\shell\\open\\command" /ve \
        /d "\"$winprog\" \"%1\"" /f >/dev/null
    printf 'prefix: %s: -> %s\n' "$s" "$winprog"

    [ $xdg = 1 ] || continue
    apps=${XDG_DATA_HOME:-$HOME/.local/share}/applications
    mkdir -p "$apps"
    desktop=$apps/winbridge-$s.desktop
    # the desktop entry spec wants reserved characters in Exec quoted
    cat > "$desktop" <<EOF
[Desktop Entry]
Type=Application
Name=WinBridge ($s: links)
NoDisplay=true
Exec=env WB_PREFIX="$prefix" "$wb" "$winlib/cmd.exe" /c start "" %u
MimeType=x-scheme-handler/$s;
EOF
    if command -v xdg-mime >/dev/null 2>&1; then
        xdg-mime default "winbridge-$s.desktop" "x-scheme-handler/$s"
        echo "host: x-scheme-handler/$s -> $desktop"
    else
        echo "host: wrote $desktop (xdg-mime not found; register it with your desktop)"
    fi
done
