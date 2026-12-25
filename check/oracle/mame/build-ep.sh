#!/bin/sh
set -eu
if [ $# -gt 1 ]; then
    echo "usage: check/oracle/mame/build-ep.sh [cache dir]" >&2
    exit 2
fi
commit=a8572262e93dbc7125d34ba01ce05440044c5beb
raw=https://raw.githubusercontent.com/mamedev/mame/$commit
here=$(cd "$(dirname "$0")" && pwd)
cache=${1:-$HOME/.cache/relift/mame-oracle}
cxx=${CXX:-clang++}
src=$cache/src-$commit
mkdir -p "$cache/bin"
while read -r sum path; do
    out=$src/$path
    if ! echo "$sum  $out" | sha256sum -c - >/dev/null 2>&1; then
        mkdir -p "$(dirname "$out")"
        curl -fsSL --retry 3 -o "$out.part" "$raw/$path"
        echo "$sum  $out.part" | sha256sum -c --quiet -
        mv "$out.part" "$out"
    fi
done < "$here/ep-sources.txt"
$cxx -std=c++20 -O1 -w -I"$here/ep" -I"$src/src/mame/enterprise" -I"$src/src/devices" -I"$src/src/emu" \
    "$here/ep/ep-step.cpp" "$src/src/mame/enterprise/dave.cpp" "$src/src/mame/enterprise/nick.cpp" \
    "$src/src/emu/video/resnet.cpp" -o "$cache/bin/ep-step"
echo "$cache/bin/ep-step"
