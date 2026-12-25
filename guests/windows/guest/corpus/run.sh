#!/bin/sh
# Runs every corpus program in $1 under Wine (or natively on Windows) from
# a scratch folder and writes <name>.out (standard output, then the exit
# code) into $2. WINEPREFIX must be set on a host that is not Windows.
set -u
here=$(cd "$(dirname "$0")" && pwd)
bin=$(cd "$1" && pwd)
host=$(uname -s)
out=$2
mkdir -p "$out"
out=$(cd "$out" && pwd)
work=$out/work
mkdir -p "$work"
cd "$work"
machine() {
    od -An -tx2 -j "$(($(od -An -tu4 -j60 -N4 "$1") + 4))" -N2 "$1" | tr -d ' '
}
for exe in "$bin"/*.exe; do
    name=$(basename "$exe" .exe)
    if [ "$(machine "$exe")" = aa64 ] && [ "$(uname -m)" != aarch64 ] && [ "$(uname -m)" != arm64 ]; then
        [ -n "${WINE_ARM64:-}" ] || { echo "run.sh: $name is an ARM64 program and WINE_ARM64 names no arm64 runner" >&2; exit 1; }
        RELIFT_CORPUS=yes RELIFT_JIT_VERIFY=1 WINEDEBUG=-all $WINE_ARM64 "$exe" one "two words" 3 >"$out/$name.out" 2>"$out/$name.err"
        echo "exit $?" >>"$out/$name.out"
        continue
    fi
    case "$host" in
    MINGW* | MSYS* | CYGWIN*) set -- "$exe" ;;
    Linux)
        if [ "$name" = jitregions ] && [ "${RELIFT_CHECK_HOST_MAPS:-0}" = 1 ] && [ -f "$bin/relift_win.dll" ]; then
            set -- python3 "$here/scan-wx.py" wine "$exe"
        else
            set -- wine "$exe"
        fi ;;
    *) set -- wine "$exe" ;;
    esac
    RELIFT_CORPUS=yes RELIFT_JIT_VERIFY=1 WINEDEBUG=-all "$@" one "two words" 3 >"$out/$name.out" 2>"$out/$name.err"
    echo "exit $?" >>"$out/$name.out"
done
