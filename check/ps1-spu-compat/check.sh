#!/usr/bin/env bash
# Run from repo root on Linux, with a private copy of a lifted PS1 game's
# C sources (lift/*.c), game.exe and cue/bin (disc/). No guest data in git.
set -euo pipefail
umask 077
D=$PWD/check/ps1-spu-compat
B=${BUILD:-$PWD/.proof/build}
mkdir -p "$B"
export TMPDIR=$B
ulimit -c 0
P=$B/obj/guests/ps1
C=$B/obj/core
R=$PWD/runtime
I=(-I"$R/core/include" -I"$R/core" -I"$R/guests/ps1" -I"$R/guests/ps1/run" -I"$R/guests/ps1/run/include" -I"$R/cpus/r3000a" -I"$R/cpus/r3000a/include")
cc=(clang -O2 -std=c11 -D_GNU_SOURCE "${I[@]}")
case ${1:-} in
build)
    test -s "$R/guests/ps1/spu_voice.c"
    make -s -C runtime -j1 BUILD="$B" "$B/ps1_tests" "$B/librelift_core.a" "$B/librelift_ps1_run.a" "$B/librelift_ps1.a" "$B/librelift_r3000a.a"
    # The old TU is input to the compiler only; don't emit diagnostic excerpts.
    git show 52de4385937471f7bfda173297f7859d60fd40d7:runtime/guests/ps1/spu_voice.c |
        "${cc[@]}" -DRL_BUILDING_RUNTIME -DRL_CHECKS -w -x c -c - -o "$B/gate.o" 2>/dev/null
    objcopy --redefine-sym ps1_spu_key=gate_key --redefine-sym ps1_spu_voices_step=gate_step "$B/gate.o" "$B/renamed.o"
    ;;
sweep)
    "${cc[@]}" -Wall -Wextra -Werror "$D/wrap.c" "$B/renamed.o" "$P/spu_voice.o" \
        -Wl,--start-group "$B"/librelift_{ps1,r3000a,core}.a -Wl,--end-group -lpthread -lm -o "$B/wrap"
    "$B/wrap"
    "${cc[@]}" -Wall -Wextra -Werror "$D/sweep.c" "$B/renamed.o" "$P/spu_voice.o" -o "$B/sweep"
    if "$B/sweep" inject 2>"$B/injected.log"; then echo 'missed negative control' >&2; exit 1; else test $? = 1; fi
    grep -F "block scenario=0 frame=11 outputs byte=0" "$B/injected.log"
    "$B/sweep"
    ;;
tests)
    objs=()
    for x in "$P"/*.o; do [[ $x == "$P/spu_voice.o" ]] || objs+=("$x"); done
    for v in gate candidate; do
        o=$B/gate.o
        if [[ $v == candidate ]]; then o=$P/spu_voice.o; fi
        "${cc[@]}" "$D/trace.c" -Wl,--wrap=ps1_spu_output "$P"/tests/*.o "$C/tests/runner.o" "$C"/*.o "${objs[@]}" "$o" -o "$B/$v-tests" -lpthread -lm
        RELIFT_TEST_NOFORK=1 "$B/$v-tests" spu 3>"$B/$v-tests.pcm"
    done
    test -s "$B/gate-tests.pcm"
    cmp "$B/gate-tests.pcm" "$B/candidate-tests.pcm"
    wc -c "$B"/*-tests.pcm
    "$B/ps1_tests"
    ;;
lift)
    rd=${2:?private game directory}
    mkdir -p "$B/lift"
    for src in "$rd"/lift/{shard*,unit}.c; do
        obj=$B/lift/${src##*/}.o
        if [[ ! -e $obj || $src -nt $obj ]]; then
            flock "$B/../job.lock" "${cc[@]}" -O1 -I"$rd/lift" -c "$src" -o "$obj"
        fi
    done
    ;;
game)
    L=("$B/librelift_core.a" "$B/librelift_ps1_run.a" "$B/librelift_ps1.a" "$B/librelift_r3000a.a")
    v=${2:?gate or candidate}
    rd=${3:?private game directory}
    cue=${4:?cue name}
    n=${5:-4000}
    o=$B/gate.o
    if [[ $v == candidate ]]; then o=$P/spu_voice.o; else test "$v" = gate; fi
    "${cc[@]}" "$D/game.c" -Wl,--wrap=ps1_spu_key "$B"/lift/*.o "$o" "${L[@]}" "${L[@]}" -lpthread -lm -ldl -o "$B/game"
    RELIFT_PS1_FRAME_LIMIT=$n RELIFT_PS1_SPU_OUT=$B/$v.pcm timeout 540 "$B/game" "$rd/game.exe" "$rd/disc/$cue" >"$B/$v.log" 2>"$B/$v.err"
    python3 "$D/frames.py" "$B/$v" "$n" >"$B/$v.sha256"
    if [[ $v == candidate ]]; then
        cmp "$B/gate.sha256" "$B/candidate.sha256"
        cmp "$B/gate.pcm" "$B/candidate.pcm"
        sha256sum "$B"/{gate,candidate}.{pcm,sha256}
    fi
    ;;
*) echo 'usage: check.sh build|sweep|tests|lift DIR|game [gate|candidate DIR CUE [N]]' >&2; exit 2;;
esac