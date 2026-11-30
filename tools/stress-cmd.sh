#!/bin/sh
# stress-cmd.sh [runs] - run tests/scripts/basic.bat through cmd.exe repeatedly
# and compare with the reference output.
cd "$(dirname "$0")/.." || exit 1
runs=${1:-8}
fail=0
i=1
while [ "$i" -le "$runs" ]; do
    WB_PREFIX="$PWD/build/prefix" WB_ENV_WBTEST_BIN="Z:$PWD/build/tests" \
        timeout 60 ./build/winbridge build/lib/x86_64-windows/cmd.exe /c "Z:$PWD/tests/scripts/basic.bat" alpha beta \
        > build/tests/stress-cmd.out 2>&1
    cmp -s build/tests/stress-cmd.out tests/expected/script_basic.out || { fail=$((fail + 1)); echo "run $i differs"; }
    i=$((i + 1))
done
echo "cmd.exe script: $((runs - fail))/$runs runs matched"
[ "$fail" -eq 0 ]
