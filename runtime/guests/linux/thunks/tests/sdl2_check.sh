#!/bin/sh
# Builds the SDL2 scenario natively for i386 (the oracle, against the
# system's i386 libSDL2) and on the host through the generated SDL2 thunks,
# runs both with SDL's dummy drivers and compares their reports.
#
# Usage: sdl2_check.sh <out-dir>. Needs zig (ZIG overrides), a host C
# compiler (CC, default cc), host and i386 libSDL2-2.0.so.0 (LIB32, default
# /usr/lib32) and a kernel that runs i386 programs.
set -eu
out=${1:?usage: sdl2_check.sh <out-dir>}
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../../../.." && pwd)
zig=${ZIG:-zig}
cc=${CC:-cc}
lib32=${LIB32:-/usr/lib32}
mkdir -p "$out"

"$zig" cc -target x86-linux-gnu -O2 -o "$out/sdl2_native" "$here/sdl2_native.c" -ldl -Wl,-rpath,"$lib32"
"$cc" -std=gnu11 -O2 -Wall -Wextra -Werror -I"$root/runtime/core/include" -I"$root/runtime/core" -o "$out/sdl2_harness" \
    "$here/sdl2_harness.c" "$here/../tg.c" "$root/runtime/core/finish.c" "$here/../sdl2_hand.c" "$here/../gen/sdl2/tg_sdl2.c" -ldl -lpthread

run() {
    env SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy LANG=de_DE.UTF-8 LANGUAGE=de_DE:fr_CA \
        THUNKGEN_FILE="$out/sdl2_stream.bin" "$@"
}
run env LD_LIBRARY_PATH="$lib32" "$out/sdl2_native" > "$out/sdl2_native.txt" 2>&1
"$cc" -std=gnu11 -O2 -Wall -Wextra -Werror -I"$root/runtime/core/include" -I"$root/runtime/core" -o "$out/errno_test" \
    "$here/errno_test.c" "$here/../tg.c" "$root/runtime/core/finish.c" -ldl -lpthread
"$out/errno_test"
run "$out/sdl2_harness" > "$out/sdl2_thunks.txt" 2>&1
if cmp -s "$out/sdl2_native.txt" "$out/sdl2_thunks.txt"; then
    echo "sdl2: thunks match native i386 ($(wc -l < "$out/sdl2_native.txt") lines)"
else
    diff "$out/sdl2_native.txt" "$out/sdl2_thunks.txt" || true
    echo "sdl2: thunks differ from native i386" >&2
    exit 1
fi
