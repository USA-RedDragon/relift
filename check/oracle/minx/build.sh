#!/bin/sh
set -eu
if [ $# -ne 2 ]; then
    echo "usage: check/oracle/minx/build.sh MAME_SRC OUT" >&2
    exit 2
fi
src=$1/src/devices/cpu/minx
here=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$(dirname "$2")"
for f in minx.cpp minx.h minxd.h minxfunc.h minxops.h minxopce.h minxopcf.h; do
    [ -f "$src/$f" ] || { echo "$src/$f is missing" >&2; exit 1; }
done
${CXX:-zig c++} -std=c++17 -O1 -w -I "$here/shim" -I "$src" \
    -include "$here/shim/emu.h" \
    "$here/minx-step.cpp" "$src/minx.cpp" -o "$2"
echo "$2"
