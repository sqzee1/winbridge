#!/bin/sh
# stress.sh [runs] [exe] - run a test exe repeatedly to shake out races.
runs=${1:-30}
exe=${2:-build/tests/nt_basic.exe}
fail=0
i=1
while [ "$i" -le "$runs" ]; do
    if ! timeout 30 ./build/winbridge "$exe" >/dev/null 2>&1; then
        fail=$((fail + 1))
        echo "run $i failed"
    fi
    i=$((i + 1))
done
echo "$exe: $((runs - fail))/$runs runs passed"
[ "$fail" -eq 0 ]
