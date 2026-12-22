#!/bin/sh
set -eu
n=$1
if [ -f "lift/$n/skip" ]; then
    printf 'skipped: %s\n' "$(cat "lift/$n/skip")" > "out/$n.err"
    exit 0
fi
for f in "lift/$n/"*.c; do
    o=obj/$n.$(basename "$f").o
    [ "$o" -nt "$f" ] || clang -std=c11 -O0 -D_GNU_SOURCE -Wno-unused-label \
        -I"$RT/core/include" -I"$RT/core" -I"$RT/cpus/r3000a/include" -I"$RT/cpus/r3000a" \
        -I"$RT/guests/ps1" -I"$RT/guests/ps1/run" -I"$RT/guests/ps1/run/include" -I"lift/$n" \
        -c "$f" -o "$o"
done
set -- "$B/librelift_core.a" "$B/librelift_ps1_run.a" "$B/librelift_ps1.a" "$B/librelift_r3000a.a"
clang obj/harness.o "obj/$n."*.o "$@" "$@" $(cat ldlibs.txt) -lpthread -lm -ldl -o "bin/$n"
set -- "lift/$n/prog.exe"
[ -z "$DISC" ] || set -- "$@" "$DISC"
status=0
RELIFT_PS1_FRAME_LIMIT=$FRAMES RELIFT_PS1_TIME_LIMIT=$WALL RELIFT_PS1_VRAM_OUT=out/$n.vram \
    timeout "$((WALL + 20))" "bin/$n" "$@" > "out/$n.out" 2> "out/$n.err" < /dev/null || status=$?
printf '\nexit %s\n' "$status" >> "out/$n.err"
