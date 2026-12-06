#!/bin/sh
# The Windows corpus check: builds every program with zig, lifts each with
# $RELIFT, runs the lifted images under Wine (WINEPREFIX) and, when
# WINVM_DIR and VM_SCRIPTS are set, in the Windows test VM, and compares
# each run's output with expected/<name>.out (recorded from the native
# programs, identical under Wine and on Windows). A lifted run must also
# report no call through the safety net (RELIFT_STATS=1), or exactly the
# count expected/<name>.net holds for a program that calls guest code from
# code it writes at run time. With PROGRAMS set
# (names, separated by spaces), only those are lifted, run and compared.
#   check.sh WORKDIR
set -u
here=$(cd "$(dirname "$0")" && pwd)
work=$1
mkdir -p "$work"
work=$(cd "$work" && pwd)
"$here/build.sh" "$work/native" || exit 1
wanted() {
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
        if cmp -s "$want" "$got"; then
            echo "ok   $2 ${name%.out}"
        else
            echo "FAIL $2 ${name%.out}"
            diff "$want" "$got" | head -20
            fail=1
        fi
        nets=0
        [ -f "$here/expected/${name%.out}.net" ] && nets=$(cat "$here/expected/${name%.out}.net")
        if ! grep -q " $nets calls\? through the safety net" "$1/${name%.out}.err"; then
            echo "FAIL $2 ${name%.out}: safety net used or no stats line"
            grep 'relift' "$1/${name%.out}.err" | head -5
            fail=1
        fi
    done
}
RELIFT_STATS=1 "$here/run.sh" "$work/lifted/bin" "$work/wine"
compare "$work/wine" wine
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
