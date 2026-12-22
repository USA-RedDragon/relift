#!/bin/sh
# Tests the runtime's GDB server (core/gdbstub.c) with a real gdb: starts the
# Switch layer's test guest serving on a port (the switch_tests test
# gdb_serve_for_a_debugger), then gdb in batch mode attaches, lists the
# threads, walks the guest backtrace of three nested calls (monitor bt and
# bt with relift_guest.py), names $pc and x30 - 4 with monitor sym, reads x0 and
# guest memory, writes x2, stops at a breakpoint and a write watchpoint
# (x86-64 and arm64 hosts), writes a word, and detaches; then the same for a GBA run
# (gba_run_tests gdb_serve_a_gba_run_for_a_debugger) with gdb's arm target,
# and an N64 run (n64_run_tests) with gdb's mips target.
#
#   sh tools/gdb/stub-test.sh [build dir]    (from runtime/, after make)
#
# Skips with exit status 0 when gdb is not installed.
set -eu

build=${1:-build/host}
tests=$build/switch_tests
here=$(cd "$(dirname "$0")" && pwd)
core=$here/../../core

# A player package builds the runtime with RL_NO_DEBUG_STUB: no server is in the program.
mkdir -p "$build/gdb-stub"
${CC:-cc} -std=c11 -D_GNU_SOURCE -DRL_BUILDING_RUNTIME -DRL_NO_DEBUG_STUB -I"$core/include" -I"$core" -c \
    "$core/gdbstub.c" -o "$build/gdb-stub/off.o"
# Only rl_gdb_start stays: it warns that debug.gdb and debug.trace_fn need a development build and starts nothing.
if nm "$build/gdb-stub/off.o" | grep 'rl_gdb' | grep -v ' T rl_gdb_start$' | grep -q .; then
    echo "stub-test: gdbstub.c built with RL_NO_DEBUG_STUB still defines rl_gdb symbols besides rl_gdb_start"; exit 1
fi

case "$(uname -s)-$(uname -m)" in
Linux-x86_64 | Linux-aarch64)
    ${CC:-cc} -std=c11 -D_GNU_SOURCE -DRL_BUILDING_RUNTIME -I"$core/include" -I"$core" -ffunction-sections \
        -DRL_DEV_RUN "$here/tests/trap-test.c" "$core/gdbtrap.c" "$core/report.c" -Wl,--gc-sections,--wrap=mmap,--wrap=mprotect,--wrap=mremap -o "$build/gdb-stub/trap-test"
    "$build/gdb-stub/trap-test"
    ${CC:-cc} -std=c11 -D_GNU_SOURCE -DRL_BUILDING_RUNTIME -I"$core/include" -I"$core" -pthread -ffunction-sections \
        "$here/park-test.c" "$core/thread.c" "$core/dispatch.c" -Wl,--gc-sections,--wrap=nanosleep -o "$build/gdb-stub/park-test"
    for scenario in create wait exit timeout foreign capacity fork fork-exclusive; do
        "$build/gdb-stub/park-test" "$scenario"
    done
    wrap=-Wl,--wrap=open,--wrap=mprotect,--wrap=mremap
    ;;
Darwin-arm64 | Darwin-x86_64) wrap= ;;
*) wrap=skip ;;
esac
if [ "$wrap" != skip ]; then
    ${CC:-cc} -std=c11 -D_GNU_SOURCE -D_DARWIN_C_SOURCE -DRL_BUILDING_RUNTIME -I"$core/include" -I"$core" -pthread \
        "$here/tests/trap-race.c" "$core/gdbtrap.c" $wrap -o "$build/gdb-stub/trap-race"
    "$build/gdb-stub/trap-race"
fi

# The stub speaks AArch64 registers, so the debugger must know that target. A distribution's plain gdb is often
# built for the host only (Ubuntu's: `set architecture aarch64` is an undefined item) and gdb-multiarch is the one
# that knows it. GDB=<program> overrides the search.
gdb_bin=${GDB:-}
if [ -z "$gdb_bin" ]; then
    for cand in gdb-multiarch gdb; do
        if command -v "$cand" >/dev/null 2>&1 && "$cand" -batch -nx -ex "set architecture aarch64" >/dev/null 2>&1; then
            gdb_bin=$cand
            break
        fi
    done
fi
if [ -z "$gdb_bin" ]; then
    if command -v gdb >/dev/null 2>&1 || command -v gdb-multiarch >/dev/null 2>&1; then
        msg="no installed gdb knows the aarch64 target (install gdb-multiarch)"
    else
        msg="gdb is not installed"
    fi
    if [ -n "${CI:-}" ]; then
        echo "stub-test: failed, $msg"
        exit 1
    fi
    echo "stub-test: skipped, $msg"
    exit 0
fi
out=$build/gdb-stub
mkdir -p "$out"
port=$((30000 + $$ % 20000))
: >"$out/serve.log"
RELIFT_VIDEO=headless RELIFT_GDB_TEST_PORT=$port "$tests" gdb_serve_for_a_debugger >"$out/serve.log" 2>&1 &
pid=$!
heap=
for _ in $(seq 1 200); do
    heap=$(sed -n 's/^gdb-serve: heap \(0x[0-9a-f]*\)$/\1/p' "$out/serve.log")
    [ -n "$heap" ] && break
    sleep 0.05
done
if [ -z "$heap" ]; then
    echo "stub-test: the test guest did not start"; cat "$out/serve.log"; kill $pid 2>/dev/null; exit 1
fi
"$gdb_bin" -batch -nx -iex "set debuginfod enabled off" -ex "set architecture aarch64" ${GDB_DEBUG:+-ex "set debug remote 1"} \
    -ex "source $here/relift_guest.py" -ex "target remote 127.0.0.1:$port" -ex 'info threads' -ex 'monitor bt' -ex bt \
    -ex 'monitor sym $pc' -ex 'monitor sym x30 - 4' -ex 'p/x $x0' -ex "x/2gx $heap" \
    -ex 'set $x2 = 0x42' -ex 'break *0x8001000' -ex continue -ex 'p/x $pc' -ex delete \
    -ex "watch *(long *)($heap + 0x40)" -ex continue -ex continue -ex continue -ex continue -ex delete \
    -ex "set {int}($heap + 16) = 1" -ex detach >"$out/gdb.log" 2>&1 || true
# The test guest ends when gdb has written its word; a failed run leaves it waiting for 30 s and exiting non-zero.
rc=0
wait $pid || rc=$?
fail=0
expect() {
    grep -q "$1" "$out/gdb.log" || { echo "stub-test: gdb output lacks: $1"; fail=1; }
}
expect 'Thread 1 '
expect '0x123456789abcdef'
expect '0x1122334455667788'
expect '0x99aabbccddeeff00'
# The test guest stops in the innermost of three nested calls (frame records at heap + 0xf00).
expect "#2 $(printf '0x%x' $((heap + 0x814))) nest+0x800 outer"
expect "#2  $(printf '0x%016x' $((heap + 0x814))) in nest+0x800 outer ()"
if grep -q '^#3 ' "$out/gdb.log"; then echo "stub-test: bt goes past the outermost guest frame"; fail=1; fi
# monitor reads registers of the current thread: gdb sends the text unevaluated.
expect '^nest+0xa00 inner$'
expect '^nest+0x900 mid$'
case $(uname -m) in x86_64 | aarch64) traps=1 ;; *) traps= ;; esac
if [ -n "$traps" ]; then
    expect 'Breakpoint 1, 0x0000000008001000'
    expect 'atchpoint 2: '
    expect 'New value'
fi
[ $rc -eq 0 ] || { echo "stub-test: the test guest failed ($rc), $gdb_bin did not finish its session"; cat "$out/serve.log"; fail=1; }
[ $fail -eq 0 ] || { cat "$out/gdb.log"; exit 1; }

# The GBA: gdb's arm target, one thread stopped at a sync point, registers, the bus and the I/O registers by peek. The run counts until gdb
# writes 1 to the word at 0x03000000.
gba=$build/gba_run_tests
if [ -x "$gba" ] && "$gdb_bin" -batch -nx -ex "set architecture arm" >/dev/null 2>&1; then
    : >"$out/gba-serve.log"
    RELIFT_VIDEO=headless RELIFT_GDB_TEST_PORT=$((port + 1)) "$gba" gdb_serve_a_gba_run_for_a_debugger >"$out/gba-serve.log" 2>&1 &
    gpid=$!
    ready=
    for _ in $(seq 1 200); do
        if grep -q 'gdb-serve: gba' "$out/gba-serve.log"; then ready=1; break; fi
        sleep 0.05
    done
    if [ -z "$ready" ]; then
        echo "stub-test: the GBA guest did not start"; cat "$out/gba-serve.log"; kill "$gpid" 2>/dev/null || :; wait "$gpid" 2>/dev/null || :; exit 1
    fi
    "$gdb_bin" -batch -nx -iex "set debuginfod enabled off" -ex "set architecture arm" \
        -ex "target remote 127.0.0.1:$((port + 1))" -ex 'info threads' -ex 'p/x $r5' -ex 'p/x $pc' -ex 'p/x $cpsr' \
        -ex 'x/2hx 0x04000200' \
        -ex 'break *0x8000204' -ex continue -ex 'p/x $r0' -ex continue -ex 'p/x $r0' -ex 'delete' \
        -ex 'watch *(int *)0x3000010' -ex continue -ex 'p/x $pc' -ex continue -ex 'p/x $pc' -ex 'delete' \
        -ex 'set {int}0x03000000 = 1' -ex detach >"$out/gba-gdb.log" 2>&1 || true
    grc=0
    wait $gpid || grc=$?
    for want in 'Thread 1 ' '= 0x55' '= 0x8000204' '= 0x1f' '0x4000200:	0x0000	0x0000' 'Breakpoint 1, 0x0*8000204' \
        'atchpoint 2: \*(int \*)0x3000010' 'New value'; do
        grep -q "$want" "$out/gba-gdb.log" || { echo "stub-test: the GBA session lacks: $want"; fail=1; }
    done
    [ $grc -eq 0 ] || { echo "stub-test: the GBA run failed ($grc)"; cat "$out/gba-serve.log"; fail=1; }
    [ $fail -eq 0 ] || { cat "$out/gba-gdb.log"; exit 1; }
fi
# The N64: gdb's mips target (big-endian), one thread at a sync point, RDRAM by kseg0 address. The run counts until
# gdb writes 1 to the word at 0x80002000.
n64=$build/n64_run_tests
if [ -x "$n64" ] && "$gdb_bin" -batch -nx -ex "set architecture mips:4300" >/dev/null 2>&1; then
    : >"$out/n64-serve.log"
    RELIFT_VIDEO=headless RELIFT_GDB_TEST_PORT=$((port + 2)) "$n64" gdb_serve_an_n64_run_for_a_debugger >"$out/n64-serve.log" 2>&1 &
    npid=$!
    ready=
    for _ in $(seq 1 200); do
        if grep -q 'gdb-serve: n64' "$out/n64-serve.log"; then ready=1; break; fi
        sleep 0.05
    done
    if [ -z "$ready" ]; then
        echo "stub-test: the N64 guest did not start"; cat "$out/n64-serve.log"; kill "$npid" 2>/dev/null || :; wait "$npid" 2>/dev/null || :; exit 1
    fi
    "$gdb_bin" -batch -nx -iex "set debuginfod enabled off" -ex "set endian big" \
        -ex "target remote 127.0.0.1:$((port + 2))" -ex 'info threads' -ex 'p/x $t1' -ex 'p/x $pc' \
        -ex 'x/wx 0x80002004' -ex 'set {int}0x80002000 = 1' -ex detach >"$out/n64-gdb.log" 2>&1 || true
    nrc=0
    wait $npid || nrc=$?
    for want in 'Thread 1 ' '= 0x99' '= 0x80001004' '0x80002004:.0x12345678'; do
        grep -q "$want" "$out/n64-gdb.log" || { echo "stub-test: the N64 session lacks: $want"; fail=1; }
    done
    [ $nrc -eq 0 ] || { echo "stub-test: the N64 run failed ($nrc)"; cat "$out/n64-serve.log"; fail=1; }
    [ $fail -eq 0 ] || { cat "$out/n64-gdb.log"; exit 1; }
fi
echo "stub-test: ok"
