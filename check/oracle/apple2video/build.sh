#!/bin/sh
set -eu
commit=6065dea60b64442a9a64076c61c2093893e6d400
here=$(cd "$(dirname "$0")" && pwd)
cache=${1:-$HOME/.cache/relift/apple2video-oracle}
build=${2:-$cache/build}
cxx=${CXX:-clang++}
src=$cache/src

mkdir -p "$src" "$build/bin"
while read -r sum path; do
    dest=$src/${path##*/}
    if ! echo "$sum  $dest" | sha256sum -c - >/dev/null 2>&1; then
        curl -fsSL -o "$dest.part" "https://raw.githubusercontent.com/mamedev/mame/$commit/$path"
        echo "$sum  $dest.part" | sha256sum -c -
        mv "$dest.part" "$dest"
    fi
done <<'SUMS'
839cf745d45ee664ebf885be4aaebffba77399e9f59487f89bccea6dca3da32a src/mame/apple/apple2video.cpp
ed81365f345d404068bc0846aa61eb05bd72ed230285a5f685ebfa407bfc0cf0 src/mame/apple/apple2video.h
SUMS

for f in apple2video.cpp apple2video.h; do
    head -1 "$src/$f" | grep -q 'license:BSD-3-Clause'
done

$cxx -std=c++20 -O1 -w -I"$here/shim" -I"$src" \
    "$here/apple2video-mame-step.cpp" "$here/tu-a2v.cpp" -o "$build/bin/apple2video-mame-step"

cc=${CC:-clang}
repo=$(cd "$here/../../.." && pwd)
$cc -std=c11 -O1 -Wall -Wextra -I"$repo/runtime/core/include" -I"$repo/runtime/core" -I"$repo/runtime/guests/apple2" \
    "$here/apple2video-ours-step.c" "$repo/runtime/guests/apple2/video.c" "$repo/runtime/guests/apple2/font.c" \
    "$repo/runtime/guests/apple2/machine.c" -o "$build/bin/apple2video-ours-step"
echo "$build/bin"
