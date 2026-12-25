#!/bin/sh
set -eu
if [ $# -gt 1 ]; then
    echo "usage: check/oracle/mame/build-step.sh [cache dir]" >&2
    exit 2
fi
commit=6065dea60b64442a9a64076c61c2093893e6d400
raw=https://raw.githubusercontent.com/mamedev/mame/$commit
here=$(cd "$(dirname "$0")" && pwd)
cache=${1:-$HOME/.cache/relift/mame-oracle}
cxx=${CXX:-clang++}
src=$cache/src-$commit
mkdir -p "$cache/bin" "$cache/build"
while read -r sum path; do
    out=$src/$path
    if ! echo "$sum  $out" | sha256sum -c - >/dev/null 2>&1; then
        mkdir -p "$(dirname "$out")"
        curl -fsSL --retry 3 -o "$out.part" "$raw/$path"
        echo "$sum  $out.part" | sha256sum -c --quiet -
        mv "$out.part" "$out"
    fi
done < "$here/sources.txt"
sf=$src/3rdparty/softfloat3
sfdefs="-DSOFTFLOAT_ROUND_ODD -DINLINE_LEVEL=5 -DSOFTFLOAT_FAST_DIV32TO16 -DSOFTFLOAT_FAST_DIV64TO32 -DSOFTFLOAT_FAST_INT64 -DLITTLEENDIAN=1"
objs=
for c in "$sf"/source/*.c "$sf"/source/8086/*.c; do
    o=$cache/build/$(basename "$c" .c).o
    $cxx -x c++ -std=c++17 -O1 -w -DLSB_FIRST $sfdefs -I"$sf/build/MAME" -I"$sf/source/include" -I"$sf/source/8086" -c "$c" -o "$o"
    objs="$objs $o"
done
$cxx -std=c++20 -O1 -w -DLSB_FIRST $sfdefs -I"$here" -I"$src/src/devices/cpu/v810" -I"$src/src/lib/util" -I"$src/3rdparty" \
    "$here/v810-step.cpp" "$src/src/devices/cpu/v810/v810.cpp" $objs -o "$cache/bin/v810-step"
echo "$cache/bin/v810-step"
