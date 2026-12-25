#!/bin/sh
set -eu
commit=6065dea60b64442a9a64076c61c2093893e6d400
here=$(cd "$(dirname "$0")" && pwd)
cache=${1:-$HOME/.cache/relift/vectrex-oracle}
build=${2:-$cache/build}
cxx=${CXX:-clang++}
src=$cache/src

mkdir -p "$src/machine" "$src/miltonbradley" "$build/bin"
while read -r sum path; do
    dest=$src/${path#src/}
    case $path in
    src/devices/machine/*) dest=$src/machine/${path##*/} ;;
    src/mame/miltonbradley/*) dest=$src/miltonbradley/${path##*/} ;;
    esac
    if ! echo "$sum  $dest" | sha256sum -c - >/dev/null 2>&1; then
        curl -fsSL -o "$dest.part" "https://raw.githubusercontent.com/mamedev/mame/$commit/$path"
        echo "$sum  $dest.part" | sha256sum -c -
        mv "$dest.part" "$dest"
    fi
done <<'SUMS'
16fe204c1fee26ce109e9f0d7f366be1e89e01ebb76e1b3a14e4b0f42aa42218 src/devices/machine/6522via.cpp
eb53f10a431b01229f61c5dadb86f7d07f7e31e4f14fa8b94548a311a6842fab src/devices/machine/6522via.h
de6934faab92dc7350d939f1d7a9d2d90922fe88a1b715da4d8d732b550293ed src/mame/miltonbradley/vectrex.cpp
7c6c5aff053ae058d408020210acbf513ea1883364018b4ffc277394641c8179 src/mame/miltonbradley/vectrex.h
d2759a1a56e32f472557775b3aa31322645211be7fa617f00513da84802758e3 src/mame/miltonbradley/vectrex_m.cpp
32eb22b9ece3f4dd055b6da783866fd9342a10351ce20e536297d0e0271baef6 src/mame/miltonbradley/vectrex_v.cpp
SUMS

$cxx -std=c++20 -O1 -w -I"$here/shim" -I"$src" -I"$src/machine" -I"$src/miltonbradley" \
    "$here/vectrex-beam-step.cpp" "$here/tu-via.cpp" "$here/tu-vx_v.cpp" "$here/tu-vx_m.cpp" -o "$build/bin/vectrex-beam-step"

cc=${CC:-clang}
repo=$(cd "$here/../../.." && pwd)
$cc -std=c11 -O1 -Wall -Wextra -I"$repo/runtime/core/include" -I"$repo/runtime/core" -I"$repo/runtime/guests/vectrex" -I"$repo/runtime/chips/via6522" -I"$repo/runtime/third_party/emu2149" \
    "$here/vectrex-ours-step.c" "$repo/runtime/guests/vectrex/vectrex.c" "$repo/runtime/guests/vectrex/beam.c" \
    "$repo/runtime/guests/vectrex/ay.c" "$repo/runtime/chips/via6522/via6522.c" \
    "$repo/runtime/third_party/emu2149/emu2149.c" -o "$build/bin/vectrex-ours-step"
echo "$build/bin"
