#!/bin/sh
set -eu
if [ $# -gt 1 ]; then
    echo "usage: check/oracle/ep128emu/build.sh [cache dir]" >&2
    exit 2
fi
here=$(cd "$(dirname "$0")" && pwd)
cache=${1:-$HOME/.cache/relift/ep128emu-oracle}
cxx=${CXX:-clang++}
commit=9054a7bcb7defb27e23390196c07152f387b3a37
sha256=9cb3059cc616a03028b20733f0b16819a54b049e4fce6415640e31a4cb7db1f6
tarball=$cache/ep128emu-$commit.tar.gz
mkdir -p "$cache/bin"
if [ ! -f "$tarball" ]; then
    curl -fsSL -o "$tarball.part" "https://codeload.github.com/istvan-v/ep128emu/tar.gz/$commit"
    mv "$tarball.part" "$tarball"
fi
echo "$sha256  $tarball" | sha256sum -c -
rm -rf "$cache/src" "$cache/build"
mkdir -p "$cache/src" "$cache/build"
tar xzf "$tarball" -C "$cache/src"
src=$cache/src/ep128emu-$commit/src
for p in "$here"/patches/*.patch; do
    [ -f "$p" ] || continue
    patch -d "$cache/src/ep128emu-$commit" -p1 < "$p"
done
for f in dave nick memory bplist fileio system decompm2 compress comprlib; do
    $cxx -std=c++11 -O1 -w -I"$src" -c "$src/$f.cpp" -o "$cache/build/$f.o"
done
b=$cache/build
$cxx -std=c++11 -O1 -w -I"$src" "$here/dave-step.cpp" "$b/dave.o" "$b/fileio.o" "$b/system.o" "$b/decompm2.o" \
    "$b/compress.o" "$b/comprlib.o" -o "$cache/bin/dave-step"
$cxx -std=c++11 -O1 -w -I"$src" "$here/nick-step.cpp" "$b/nick.o" "$b/memory.o" "$b/bplist.o" "$b/fileio.o" \
    "$b/system.o" "$b/decompm2.o" "$b/compress.o" "$b/comprlib.o" -o "$cache/bin/nick-step"
echo "$cache/bin/dave-step $cache/bin/nick-step"
