#!/bin/sh
# Builds the zlib scenario natively for i386 (the oracle, against the
# system's i386 libz.so.1) and on the host through the generated thunks
# (against the host's libz.so.1), runs both and compares their reports.
#
# Usage: zlib_check.sh <out-dir>. Needs zig (ZIG overrides), a host C
# compiler (CC, default cc), an i386 libz.so.1 (LIB32, default /usr/lib32),
# the pinned zlib headers (ZLIB_INCLUDE, from thunkgen-headers.sh) and a
# kernel that runs i386 programs.
set -eu
out=${1:?usage: zlib_check.sh <out-dir>}
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../../../.." && pwd)
zig=${ZIG:-zig}
cc=${CC:-cc}
lib32=${LIB32:-/usr/lib32}
zinc=${ZLIB_INCLUDE:?ZLIB_INCLUDE names no zlib header directory}
mkdir -p "$out"

"$zig" cc -target x86-linux-gnu -O2 -DHAVE_UNISTD_H=1 -DHAVE_STDARG_H=1 -idirafter "$zinc" -o "$out/zlib_native" \
    "$here/zlib_native.c" "$lib32/libz.so.1" -Wl,-rpath,"$lib32"
"$cc" -std=gnu11 -O2 -Wall -Wextra -Werror -I"$root/runtime/core/include" -I"$root/runtime/core" -o "$out/zlib_harness" \
    "$here/zlib_harness.c" "$here/../tg.c" "$root/runtime/core/finish.c" "$here/../gen/z/tg_z.c" -ldl -lpthread

"$out/zlib_native" > "$out/native.txt"
"$out/zlib_harness" > "$out/thunks.txt"
if cmp -s "$out/native.txt" "$out/thunks.txt"; then
    echo "zlib: thunks match native i386 ($(wc -l < "$out/native.txt") lines)"
else
    diff "$out/native.txt" "$out/thunks.txt" || true
    echo "zlib: thunks differ from native i386" >&2
    exit 1
fi
