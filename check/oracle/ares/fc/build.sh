#!/bin/sh
set -eu
commit=0b928930af4cc59ed99e942996f0d3c815379388
url=https://github.com/ares-emulator/ares/archive/$commit.tar.gz
sha256=c98eced8748260611073d0165e2d491645e371660537714806664ece2abe465b
here=$(cd "$(dirname "$0")" && pwd)
cache=${1:-$HOME/.cache/relift/fc-oracle}
mkdir -p "$cache"
cache=$(cd "$cache" && pwd)
build=${2:-$cache/build}
src=$cache/src
cc=${CC:-clang}
cxx=${CXX:-clang++}
jobs=${JOBS:-4}

mkdir -p "$cache/bin"
tgz=$cache/ares-$commit.tar.gz
if ! echo "$sha256  $tgz" | sha256sum -c - >/dev/null 2>&1; then
    curl -fsSL -o "$tgz.part" "$url"
    echo "$sha256  $tgz.part" | sha256sum -c -
    mv "$tgz.part" "$tgz"
fi
rm -rf "$src"
mkdir -p "$src"
tar xzf "$tgz" -C "$src" --strip-components=1
for p in "$here"/patches/*.patch; do
    if command -v patch >/dev/null 2>&1; then
        patch -s -d "$src" -p1 <"$p"
    elif top=$(cd "$src" && git rev-parse --show-toplevel 2>/dev/null); then
        git -C "$top" apply -p1 --directory="$(realpath --relative-to="$top" "$src")" "$p"
    else
        git -C "$src" apply -p1 "$p"
    fi
    echo "applied $(basename "$p")"
done

gen="Unix Makefiles"
if command -v ninja >/dev/null 2>&1; then gen=Ninja; fi
cmake -S "$here" -B "$build" -G "$gen" -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_COMPILER="$cc" -DCMAKE_CXX_COMPILER="$cxx" -DARES_SOURCE="$src"
cmake --build "$build" -j "$jobs" --target fc-oracle
cp "$build/fc-oracle" "$cache/bin/fc-oracle"
echo "$cache/bin/fc-oracle"
