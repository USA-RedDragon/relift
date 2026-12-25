#!/bin/sh
set -eu
commit=6065dea60b64442a9a64076c61c2093893e6d400
base=https://raw.githubusercontent.com/mamedev/mame/$commit/src/devices/cpu/cp1610
here=$(cd "$(dirname "$0")" && pwd)
cache=${1:-$HOME/.cache/relift/cp1610-oracle}
cxx=${CXX:-clang++}
src=$cache/mame-$commit

mkdir -p "$src" "$cache/bin"
while read -r sum name; do
    if ! echo "$sum  $src/$name" | sha256sum -c - >/dev/null 2>&1; then
        curl -fsSL -o "$src/$name.part" "$base/$name"
        echo "$sum  $src/$name.part" | sha256sum -c -
        mv "$src/$name.part" "$src/$name"
    fi
done < "$here/mame.sha256"

$cxx -std=c++17 -O1 -w -I"$here" -I"$src" "$here/cp1610-step.cpp" -o "$cache/bin/cp1610-step"
echo "$cache/bin/cp1610-step"
