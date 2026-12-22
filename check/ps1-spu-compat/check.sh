#!/usr/bin/env bash
# Run build from the repo root on Linux; it builds only the current runtime.
# For sweep, tests and game gate, set PS1_SPU_GATE_SOURCE to an authorized
# external copy of the original spu_voice.c (or - to read it from stdin).
# Keep BUILD private: it will contain linked comparisons. Never commit the
# source, build products, or the lifted game (lift/*.c, game.exe, disc/).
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

# Recompile against today's rl_ps1 layout. Hash and compile the same bytes
# without staging private source or printing compiler diagnostic excerpts.
require_gate() {
    if [[ -z ${PS1_SPU_GATE_SOURCE:-} ]]; then
        echo 'set PS1_SPU_GATE_SOURCE to the authorized private spu_voice.c' >&2
        exit 2
    fi
    gate=$B/gate.o
    python3 "$D/compile-gate.py" "$PS1_SPU_GATE_SOURCE" "${cc[@]}" \
        -DRL_BUILDING_RUNTIME -DRL_CHECKS -w -x c -c - -o "$gate"
}

case ${1:-} in
build)
    test -s "$R/guests/ps1/spu_voice.c"
    make -s -C runtime -j1 BUILD="$B" "$B/ps1_tests" "$B/librelift_core.a" "$B/librelift_ps1_run.a" "$B/librelift_ps1.a" "$B/librelift_r3000a.a"
    ;;
sweep)
    require_gate
    objcopy --redefine-sym ps1_spu_key=gate_key --redefine-sym ps1_spu_voices_step=gate_step "$gate" "$B/renamed.o"
    "${cc[@]}" -Wall -Wextra -Werror "$D/wrap.c" "$B/renamed.o" "$P/spu_voice.o" \
        -Wl,--start-group "$B"/librelift_{ps1,r3000a,core}.a -Wl,--end-group -lpthread -lm -o "$B/wrap"
    "$B/wrap"
    "${cc[@]}" -Wall -Wextra -Werror "$D/sweep.c" "$B/renamed.o" "$P/spu_voice.o" -o "$B/sweep"
    if "$B/sweep" inject 2>"$B/injected.log"; then echo 'missed negative control' >&2; exit 1; else test $? = 1; fi
    grep -F "block scenario=0 frame=11 outputs byte=0" "$B/injected.log"
    "$B/sweep"
    ;;
tests)
    require_gate
    objs=()
    for x in "$P"/*.o; do [[ $x == "$P/spu_voice.o" ]] || objs+=("$x"); done
    for v in gate candidate; do
        o=$gate
        if [[ $v == candidate ]]; then o=$P/spu_voice.o; fi
        "${cc[@]}" "$D/trace.c" -Wl,--wrap=ps1_spu_output \
            -Wl,--wrap=rl_file_save_end,--wrap=rl_clock_ns,--wrap=rl_sleep_ns,--wrap=rl_audio_count_drop \
            "$P"/tests/*.o "$C/tests/runner.o" "$C"/*.o "${objs[@]}" "$o" \
            "$P"/run/*.o "$B"/obj/cpus/r3000a/*.o -o "$B/$v-tests" -lpthread -lm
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
    if [[ $v == candidate ]]; then
        o=$P/spu_voice.o
    else
        test "$v" = gate
        require_gate
        o=$gate
    fi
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