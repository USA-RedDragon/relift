#!/bin/sh
# check/ps1-tests/run.sh: builds and runs the lifted ps1-tests suite (JaCzekanski/ps1-tests,
# MIT, the release tests.zip; never committed) headless on the runtime, one process per
# program; each program's output lands in out/<name>.{out,err,vram}.
#
# Run it in a folder holding runtime/ (a copy of the repository's runtime), harness.c
# (guests/ps1/guest/tests/harness.c), one.sh, and lift/<name>/ (the output of
#   RELIFT_PS1_SUITE_DIR=<unzipped release> RELIFT_PS1_SUITE_OUT=<folder>/lift \
#     cargo test -p relift-ps1 --test lift ps1_tests_suite_lifts -- --nocapture).
# Remote: RLOCK=cpu ~/.cache/relift/gpu-remote.sh auto <folder> -- sh run.sh
# Environment: FRAMES (vertical blanks a program runs, default 1800), WALL (seconds, default 120),
# JOBS (default 8), ONLY (run the one named program).
set -u
cd "$(dirname "$0")"
export FRAMES=${FRAMES:-1800} WALL=${WALL:-120} DISC=${DISC:-}
JOBS=${JOBS:-8}
RT=$PWD/runtime; B=$PWD/rtb
make -C runtime -j"$JOBS" BUILD="$B" "$B/librelift_core.a" "$B/librelift_ps1_run.a" "$B/librelift_ps1.a" "$B/librelift_r3000a.a" >make.log 2>&1 || { tail -20 make.log; exit 1; }
make -s -C runtime print-ldlibs > ldlibs.txt
INC="-I$RT/core/include -I$RT/core -I$RT/cpus/r3000a/include -I$RT/cpus/r3000a -I$RT/guests/ps1 -I$RT/guests/ps1/run -I$RT/guests/ps1/run/include"
mkdir -p bin out obj
clang -std=c11 -O1 -D_GNU_SOURCE -Wall $INC -c harness.c -o obj/harness.o || exit 1
if [ -n "${ONLY:-}" ]; then ls lift | grep -x "$ONLY"; else ls lift; fi | xargs -P "$JOBS" -I{} sh one.sh {}
echo done
