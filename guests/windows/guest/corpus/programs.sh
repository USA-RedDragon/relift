#!/bin/sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
target=${1:-x86_64-windows-gnu}
for src in "$here"/*.c "$here"/*.cpp; do
    [ -f "$src" ] || continue
    file=$(basename "$src")
    name=${file%.*}
    case "$target:$name" in
    aarch64*:*_a64) ;;
    aarch64*:*) [ -f "$here/${name}_a64.c" ] && continue ;;
    *:*_a64) continue ;;
    esac
    echo "$src"
done
