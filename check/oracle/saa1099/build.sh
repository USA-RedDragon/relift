#!/bin/sh
set -eu
if [ $# -gt 1 ]; then
    echo "usage: check/oracle/saa1099/build.sh [cache dir]" >&2
    exit 2
fi
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
cache=${1:-$HOME/.cache/relift/saa1099-oracle}
cxx=${CXX:-clang++}
cc=${CC:-clang}
commit=3d92322030d1e5627cbf8295bed1efc872bad6eb
sha256=dc8c9322411e2af47888f837a3a9a446706f344821e5a3a72c6aed59fa260648
tarball=$cache/saasound-$commit.tar.gz
mkdir -p "$cache/bin"
if [ ! -f "$tarball" ]; then
    curl -fsSL --retry 3 -o "$tarball.part" "https://codeload.github.com/stripwax/SAASound/tar.gz/$commit"
    mv "$tarball.part" "$tarball"
fi
echo "$sha256  $tarball" | sha256sum -c --quiet -
rm -rf "$cache/src"
mkdir -p "$cache/src"
tar xzf "$tarball" -C "$cache/src"
src=$cache/src/SAASound-$commit/src
$cxx -std=c++11 -O1 -w -I"$src" -I"$src/../include" "$here/saasound-step.cpp" "$src/SAADevice.cpp" \
    "$src/SAAAmp.cpp" "$src/SAAEnv.cpp" "$src/SAAFreq.cpp" "$src/SAANoise.cpp" -o "$cache/bin/saasound-step"
mame=$cache/mame-a8572262
raw=https://raw.githubusercontent.com/mamedev/mame/a8572262e93dbc7125d34ba01ce05440044c5beb
while read -r sum path; do
    out=$mame/$path
    if ! echo "$sum  $out" | sha256sum -c - >/dev/null 2>&1; then
        mkdir -p "$(dirname "$out")"
        curl -fsSL --retry 3 -o "$out.part" "$raw/$path"
        echo "$sum  $out.part" | sha256sum -c --quiet -
        mv "$out.part" "$out"
    fi
done < "$root/check/oracle/mame/saa-sources.txt"
$cxx -std=c++20 -O1 -w -I"$root/check/oracle/mame/ep" -I"$mame/src/devices/sound" \
    "$root/check/oracle/mame/ep/saa-step.cpp" "$mame/src/devices/sound/saa1099.cpp" -o "$cache/bin/mame-saa-step"
$cc -std=c11 -O1 -I"$root/runtime/chips/saa1099" "$here/relift-step.c" "$root/runtime/chips/saa1099/saa1099.c" \
    -o "$cache/bin/relift-saa-step"
echo "$cache/bin/saasound-step $cache/bin/mame-saa-step $cache/bin/relift-saa-step"
