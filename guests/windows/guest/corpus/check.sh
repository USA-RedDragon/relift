#!/bin/sh
# The Windows corpus check: builds every program with zig, lifts each with
# $RELIFT, runs the lifted images under Wine (WINEPREFIX) and, when
# WINVM_DIR and VM_SCRIPTS are set, in the Windows test VM, and compares
# each run's output with expected/<name>.out (recorded from the native
# programs, identical under Wine and on Windows). A lifted run must also
# report no call through the safety net (RELIFT_STATS=1), or exactly the
# count expected/<name>.net holds for a program that calls guest code from
# code it writes at run time. A program with expected/<name>.query must
# also make at most that many address queries (the stats line's count of the
# runtime's VirtualQuery calls). A program with expected/<name>.rt must
# report exactly its entries into code it wrote at run time and the pages of
# such code it holds at exit ("<entries> <pages>"). With PROGRAMS set
# (names, separated by spaces), only those are lifted, run and compared.
#   check.sh WORKDIR
set -u
here=$(cd "$(dirname "$0")" && pwd)
work=$1
mkdir -p "$work"
work=$(cd "$work" && pwd)
"$here/build.sh" "$work/native" || exit 1
listed=" $(for s in $(sh "$here/programs.sh" "${TARGET:-x86_64-windows-gnu}"); do n=$(basename "$s"); printf '%s ' "${n%.*}"; done)"
wanted() {
    case "$listed" in *" $1 "*) ;; *) return 1 ;; esac
    [ -z "${PROGRAMS:-}" ] && return 0
    case " $PROGRAMS " in *" $1 "*) return 0 ;; esac
    return 1
}
for exe in "$work/native"/*.exe; do
    wanted "$(basename "$exe" .exe)" || rm -f "$exe"
done
"$here/lift.sh" "$work/native" "$work/lifted" || exit 1
fail=0
compare() {
    for want in "$here"/expected/*.out; do
        wanted "$(basename "$want" .out)" || continue
        name=$(basename "$want")
        got=$1/$name
        err=$1/${name%.out}.err
        if cmp -s "$want" "$got"; then
            echo "ok   $2 ${name%.out}"
        else
            echo "FAIL $2 ${name%.out}"
            diff "$want" "$got" | head -20
            fail=1
        fi
        nets=0
        [ -f "$here/expected/${name%.out}.net" ] && nets=$(cat "$here/expected/${name%.out}.net")
        if ! grep -q " $nets calls\? through the safety net" "$err"; then
            echo "FAIL $2 ${name%.out}: safety net used or no stats line"
            grep 'relift' "$err" | head -5
            fail=1
        fi
        if [ "${name%.out}" = jitrewrite ] && ! grep -Fq 'relift: rtcode: compiler verifier on' "$err"; then
            echo "FAIL $2 jitrewrite: no verified compiled trace"
            fail=1
        fi
        if [ -f "$here/expected/${name%.out}.rt" ]; then
            want=$(cat "$here/expected/${name%.out}.rt")
            got=$(sed -n 's/.* \([0-9][0-9]*\) entries into run-time code, \([0-9][0-9]*\) pages of run-time code.*/\1 \2/p' \
                "$err" | tail -1)
            if [ "$got" != "$want" ]; then
                echo "FAIL $2 ${name%.out}: run-time code entries and pages ${got:-not reported}, $want expected"
                fail=1
            fi
        fi
        if [ -f "$here/expected/${name%.out}.query" ]; then
            most=$(cat "$here/expected/${name%.out}.query")
            got=$(sed -n 's/.* \([0-9][0-9]*\) address queries.*/\1/p' "$err" | tail -1)
            if [ -z "$got" ] || [ "$got" -gt "$most" ]; then
                echo "FAIL $2 ${name%.out}: ${got:-no} address queries, at most $most expected"
                fail=1
            fi
        fi
    done
}
RELIFT_STATS=1 RELIFT_CHECK_HOST_MAPS=1 "$here/run.sh" "$work/lifted/bin" "$work/wine"
compare "$work/wine" wine
if wanted jitregions && [ "$(uname -s)" = Linux ]; then
    status=0
    (cd "$work/wine/work" && RELIFT_TEST_NX=1 WINEDEBUG=-all timeout 60 wine "$work/lifted/bin/jitregions.exe") \
        >"$work/wine/nx.out" 2>"$work/wine/nx.err" || status=$?
    if [ "$status" != 70 ] || ! grep -Fq 'refusing to execute unlifted code' "$work/wine/nx.err"; then
        echo "FAIL wine jitregions: non-executable target (exit $status)"
        fail=1
    fi
fi
if [ -n "${WINVM_DIR:-}" ] && [ -n "${VM_SCRIPTS:-}" ]; then
    RELIFT_STATS=1 "$here/vm-run.sh" "$work/lifted/bin" "$work/vm" lifted
    compare "$work/vm" vm
    for want in "$here"/expected/*.out; do
        wanted "$(basename "$want" .out)" || continue
        name=$(basename "$want")
        cmp -s "$work/wine/$name" "$work/vm/$name" || { echo "FAIL wine and vm differ: $name"; fail=1; }
    done
fi
exit $fail
