#!/bin/sh
# Runs every corpus program in $1 under Wine (or natively on Windows) from
# a scratch folder and writes <name>.out (standard output, then the exit
# code) into $2. WINEPREFIX must be set on a host that is not Windows.
set -u
bin=$(cd "$1" && pwd)
out=$2
mkdir -p "$out"
out=$(cd "$out" && pwd)
work=$out/work
mkdir -p "$work"
cd "$work"
for exe in "$bin"/*.exe; do
    name=$(basename "$exe" .exe)
    case "$(uname -s)" in
    MINGW* | MSYS* | CYGWIN*) run="$exe" ;;
    *) run="wine $exe" ;;
    esac
    RELIFT_CORPUS=yes WINEDEBUG=-all $run one "two words" 3 >"$out/$name.out" 2>"$out/$name.err"
    echo "exit $?" >>"$out/$name.out"
done
