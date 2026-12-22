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
for exe in "$bin"/*.exe; do
    name=$(basename "$exe" .exe)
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
