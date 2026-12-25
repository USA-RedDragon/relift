#!/bin/sh
# Builds the Windows corpus with zig cc into $1 (default: ./bin).
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=${1:-$here/bin}
target=${TARGET:-x86_64-windows-gnu}
mkdir -p "$out"
vkinc=$out/vkinc
mkdir -p "$vkinc"
for d in vulkan vk_video; do ln -sfn "${VULKAN_HEADERS:-/usr/include}/$d" "$vkinc/$d"; done
for src in $(sh "$here/programs.sh" "$target" | grep '\.c$'); do
    name=$(basename "$src" .c)
    case "$name" in
    vulkan) extra="-I$vkinc" ;;
    d3d11) extra="-ld3d11 -ldxgi -ld3dcompiler_47 -ldxguid" ;;
    *) extra= ;;
    esac
    zig cc -target "$target" -O1 -fms-extensions "$src" -o "$out/$name.exe" -lgdi32 -luser32 $extra
done
for src in $(sh "$here/programs.sh" "$target" | grep '\.cpp$'); do
    name=$(basename "$src" .cpp)
    zig c++ -target "$target" -O1 "$src" -o "$out/$name.exe"
done
rm -f "$out"/*.pdb
