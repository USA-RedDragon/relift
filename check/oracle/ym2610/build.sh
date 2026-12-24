#!/bin/sh
set -eu
commit=0b928930af4cc59ed99e942996f0d3c815379388
url=https://github.com/ares-emulator/ares/archive/$commit.tar.gz
sha256=c98eced8748260611073d0165e2d491645e371660537714806664ece2abe465b
here=$(cd "$(dirname "$0")" && pwd)
cache=${1:-$HOME/.cache/relift/ares-oracle}
cxx=${CXX:-clang++}
src=$cache/src

mkdir -p "$cache/bin" "$cache/build"
if [ ! -f "$src/.commit-$commit" ]; then
    tgz=$cache/ares-$commit.tar.gz
    if ! echo "$sha256  $tgz" | sha256sum -c - >/dev/null 2>&1; then
        curl -fsSL -o "$tgz.part" "$url"
        echo "$sha256  $tgz.part" | sha256sum -c -
        mv "$tgz.part" "$tgz"
    fi
    rm -rf "$src"
    mkdir -p "$src"
    tar xzf "$tgz" -C "$src" --strip-components=1
    touch "$src/.commit-$commit"
fi

y=$src/thirdparty/ymfm/src
$cxx -std=c++17 -O1 -w -I"$y" "$here/ym2610-step.cpp" "$y/ymfm_opn.cpp" "$y/ymfm_adpcm.cpp" "$y/ymfm_ssg.cpp" \
    -o "$cache/bin/ym2610-step"
echo "$cache/bin/ym2610-step"
