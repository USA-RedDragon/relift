#!/bin/sh
set -eu
commit=6065dea60b64442a9a64076c61c2093893e6d400
here=$(cd "$(dirname "$0")" && pwd)
cache=${1:-$HOME/.cache/relift/m6809-oracle}
build=${2:-$cache/build}
cxx=${CXX:-clang++}
src=$cache/src

mkdir -p "$src" "$build"
while read -r sum name; do
    if ! echo "$sum  $src/$name" | sha256sum -c - >/dev/null 2>&1; then
        curl -fsSL -o "$src/$name.part" \
            "https://raw.githubusercontent.com/mamedev/mame/$commit/src/devices/cpu/m6809/$name"
        echo "$sum  $src/$name.part" | sha256sum -c -
        mv "$src/$name.part" "$src/$name"
    fi
done <<'SUMS'
601f44e2b2b87177d276f90072f8b433c10007ae508ae83deab10f76605fda89 base6x09.lst
ba2e2a018b033d4301cc00b219c698c89d0957267d1e977e0b93e1ccfd63f199 m6809.cpp
a8581492454d4123fc2548725ad9e7fec0430c0b93e072e4e92a3761a4b72d59 m6809.h
416affb0e6593dd6544576f8f298e897f69d5de0fc736583346da945c472bf60 m6809inl.h
91583a4c718c200f78b60abca9739d4d5aaf97b2c4656c5f4ffd0ff7a70a2ba2 m6809.lst
4c64da3f52075a7cbe292d8fbf51ca04f29e02fece04fc24b68e75dd0d66e547 m6809make.py
SUMS

python3 -I "$src/m6809make.py" "$src/m6809.lst" > "$build/m6809-gen.hxx"
mkdir -p "$build/bin"
$cxx -std=c++20 -O1 -w -I"$here/shim" -I"$src" -I"$build" \
    "$here/m6809-step.cpp" -o "$build/bin/m6809-step"
echo "$build/bin/m6809-step"
