#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
work=$(mktemp -d)
build=build/ci-orbis-windows-imports-$(basename "$work")
trap 'rm -rf -- "$work" "runtime/$build"' EXIT
manifest=scripts/ci/fixtures/windows-orbis-imports.txt
guard=(python3 -I scripts/ci/windows-pe-imports.py --manifest "$manifest")
make -s -C runtime -j4 BUILD="$build" OPT=-O0 ATRAC9=1 CC='zig cc' TARGET=x86_64-windows-gnu "$build/orbis_tests"
"${guard[@]}" "runtime/$build/orbis_tests"
printf 'ORBIS_PE_IMPORTS=0\n'
printf '%s\n' 'void entry(void) {}' > "$work/empty.c"
zig cc -target x86_64-windows-gnu -nostdlib -Wl,-e,entry "$work/empty.c" -o "$work/empty.exe"
printf 'LIBRARY kernel32.dll\nEXPORTS\nQueryUnbiasedInterruptTimePrecise\n' > "$work/missing.def"
zig dlltool -m i386:x86-64 -d "$work/missing.def" -l "$work/missing.a"
printf '%s\n' '__declspec(dllimport) void QueryUnbiasedInterruptTimePrecise(unsigned long long *);' \
    'void entry(void) { unsigned long long ticks; QueryUnbiasedInterruptTimePrecise(&ticks); }' > "$work/missing.c"
zig cc -target x86_64-windows-gnu -nostdlib -Wl,-e,entry "$work/missing.c" "$work/missing.a" -o "$work/missing.exe"
rc=0
"${guard[@]}" "$work/missing.exe" > "$work/missing.log" 2>&1 || rc=$?
test "$rc" = 1
grep -F 'unconfirmed Windows import: kernel32.dll QueryUnbiasedInterruptTimePrecise' "$work/missing.log"
printf 'ORBIS_PE_UNKNOWN_REJECTED=%s\n' "$rc"
rc=0
"${guard[@]}" "$work/empty.exe" > "$work/empty.log" 2>&1 || rc=$?
test "$rc" = 2
grep -F 'no imports found' "$work/empty.log"
printf 'ORBIS_PE_EMPTY_REJECTED=%s\n' "$rc"
