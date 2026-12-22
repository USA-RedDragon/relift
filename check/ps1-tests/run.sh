#!/bin/sh
set -eu
here=$(CDPATH='' cd -- "$(dirname "$0")" && pwd)
root=$(CDPATH='' cd -- "$here/../.." && pwd)
cd "${1:-$here}"
export FRAMES=${FRAMES:-1800} WALL=${WALL:-120} DISC=${DISC:-}
export RT=${PS1_RUNTIME:-$root/runtime} B=${PS1_RUNTIME_BUILD:-$PWD/rtb}
JOBS=${JOBS:-2}
mkdir -p bin out obj
make -C "$RT" -j"$JOBS" BUILD="$B" "$B/librelift_core.a" "$B/librelift_ps1_run.a" "$B/librelift_ps1.a" "$B/librelift_r3000a.a" >make.log 2>&1 || { tail -20 make.log; exit 1; }
make -s -C "$RT" print-ldlibs > ldlibs.txt
clang -std=c11 -O1 -D_GNU_SOURCE -Wall -I"$RT/core/include" -I"$RT/core" \
    -I"$RT/cpus/r3000a/include" -I"$RT/cpus/r3000a" -I"$RT/guests/ps1" \
    -I"$RT/guests/ps1/run" -I"$RT/guests/ps1/run/include" \
    -c "$root/guests/ps1/guest/tests/harness.c" -o obj/harness.o
for dir in lift/*; do
    name=${dir#lift/}
    if [ -z "${ONLY:-}" ] || [ "$name" = "$ONLY" ]; then
        printf '%s\n' "$name"
    fi
done | xargs -P "$JOBS" -I{} sh "$here/one.sh" '{}'
