#!/bin/sh
# Builds the Windows corpus with zig cc into $1 (default: ./bin).
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=${1:-$here/bin}
mkdir -p "$out"
for src in "$here"/*.c; do
    name=$(basename "$src" .c)
    zig cc -target x86_64-windows-gnu -O1 -fms-extensions "$src" -o "$out/$name.exe" -lgdi32 -luser32
done
for src in "$here"/*.cpp; do
    name=$(basename "$src" .cpp)
    zig c++ -target x86_64-windows-gnu -O1 "$src" -o "$out/$name.exe"
done
rm -f "$out"/*.pdb
