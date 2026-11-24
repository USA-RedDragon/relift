#!/bin/sh
# Builds the libasound scenario natively for i386 (the oracle, against the
# system's i386 libasound) and on the host through the generated libasound thunks,
# runs both with the null PCM and compares their reports.
#
# Usage: asound_check.sh <out-dir>. Needs zig (ZIG overrides), a host C
# compiler (CC, default cc), host and i386 libasound-2.0.so.0 (LIB32, default
# /usr/lib32) and a kernel that runs i386 programs.
set -eu
out=${1:?usage: asound_check.sh <out-dir>}
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../../../.." && pwd)
zig=${ZIG:-zig}
cc=${CC:-cc}
lib32=${LIB32:-/usr/lib32}
mkdir -p "$out"

"$zig" cc -target x86-linux-gnu -O2 -o "$out/asound_native" "$here/asound_native.c" -ldl -Wl,-rpath,"$lib32"
"$cc" -std=gnu11 -O2 -Wall -Wextra -Werror -I"$root/runtime/core/include" -o "$out/asound_harness" \
    "$here/asound_harness.c" "$here/../tg.c" "$here/../asound_hand.c" "$here/../gen/asound/tg_asound.c" -ldl -lpthread

run() {
    env SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy LANG=de_DE.UTF-8 LANGUAGE=de_DE:fr_CA \
        THUNKGEN_FILE="$out/asound_stream.bin" "$@"
}
run env LD_LIBRARY_PATH="$lib32" "$out/asound_native" > "$out/asound_native.txt" 2>&1
run "$out/asound_harness" > "$out/asound_thunks.txt" 2>&1
if cmp -s "$out/asound_native.txt" "$out/asound_thunks.txt"; then
    echo "asound: thunks match native i386 ($(wc -l < "$out/asound_native.txt") lines)"
else
    diff "$out/asound_native.txt" "$out/asound_thunks.txt" || true
    echo "asound: thunks differ from native i386" >&2
    exit 1
fi
