#!/usr/bin/env bash
set -euo pipefail
out=$(realpath "${1:?private scratch directory}")
cd "$(dirname "$0")/../../.."
export TMPDIR="$out" WINEPREFIX="$out/prefix" WINEDEBUG=-all WINEDLLOVERRIDES='mscoree,mshtml=d'
flags=(--target=x86_64-w64-windows-gnu --sysroot="${MINGW_SYSROOT:-/usr/x86_64-w64-mingw32}"
       -std=gnu11 -DRL_STATIC_RUNTIME -DRL_BUILDING_RUNTIME -O1 -ffp-contract=off
       -Icore/include -Icore -Icpus/x64/include -Icpus/x64 -Icpus/x86/include -Icpus/x86 -Iguests/windows)
mapfile -t sources < <(sed -n '/^const RUNTIME: /,/^];/s/^    "\([^"]*\)",$/\1/p' ../relift/src/windows.rs)
objects=()
clang "${flags[@]}" -c guests/windows/tests/descriptor_image.c -o "$out/dll.o"
x86_64-w64-mingw32-gcc -shared -static "$out/dll.o" -o "$out/discovery.dll"
for src in "${sources[@]}" guests/windows/tests/test_descriptor.c; do
    obj="$out/${src//\//_}.o"
    clang "${flags[@]}" -c "$src" -o "$obj"
    objects+=("$obj")
done
x86_64-w64-mingw32-gcc -static "${objects[@]}" -o "$out/descriptor.exe" -lntdll -lws2_32 -lbcrypt -luserenv
trap 'wineserver -w' EXIT
cd "$out"
wine descriptor.exe
