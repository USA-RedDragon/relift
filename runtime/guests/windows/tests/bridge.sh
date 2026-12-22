#!/usr/bin/env bash
set -euo pipefail
out=$(realpath "${1:?private scratch directory}")
cd "$(dirname "$0")/../../.."
export TMPDIR="$out" WINEPREFIX="$out/prefix" WINEDEBUG=-all WINEDLLOVERRIDES='mscoree,mshtml=d'
flags=(--target=x86_64-w64-windows-gnu --sysroot="${MINGW_SYSROOT:-/usr/x86_64-w64-mingw32}"
       -std=gnu11 -DRL_STATIC_RUNTIME -DRL_BUILDING_RUNTIME -O1 -ffp-contract=off
       -Icore/include -Icore -Icpus/x64/include -Icpus/x64 -Icpus/x86/include -Icpus/x86 -Iguests/windows)
mapfile -t sources < <(sed -n '/^const RUNTIME: /,/^];/s/^    "\([^"]*\)",$/\1/p' ../relift/src/windows.rs)
clang "${flags[@]}" -c guests/windows/tests/startup_image.c -o "$out/fixture.o"
x86_64-w64-mingw32-gcc -shared "$out/fixture.o" -Wl,--image-base=0x185000000,--disable-dynamicbase -o "$out/first.dll"
x86_64-w64-mingw32-gcc -shared "$out/fixture.o" -Wl,--image-base=0x185100000,--disable-dynamicbase -o "$out/second.dll"
objects=()
for src in "${sources[@]}"; do
    if [[ $src == guests/windows/start.c ]]; then src=guests/windows/tests/test_start.c; fi
    obj="$out/${src//\//_}.o"
    clang "${flags[@]}" -c "$src" -o "$obj"
    objects+=("$obj")
done
x86_64-w64-mingw32-gcc -static "${objects[@]}" -o "$out/bridge.exe" -lntdll -lws2_32 -lbcrypt -luserenv
trap 'wineserver -w' EXIT
RELIFT_REPORT_DIR="$(winepath -w "$out")" wine "$out/bridge.exe"
reports=$(mktemp -d "$out/reports.XXXXXX")
status=0
RELIFT_REPORT_DIR="$(winepath -w "$reports")" wine "$out/bridge.exe" --stop || status=$?
[[ $status == 70 ]]
files=("$reports"/*)
[[ ${#files[@]} == 1 ]]
grep -F 'kind: windows' "${files[0]}"
grep -F 'summary: test startup failure' "${files[0]}"
