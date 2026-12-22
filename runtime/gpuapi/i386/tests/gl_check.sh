#!/bin/sh
# Builds the OpenGL scenario natively for i386 (the oracle, against the
# system's i386 libGL and libEGL) and on the host through the generated GL
# thunks, runs both on Mesa's llvmpipe and compares their reports.
#
# Usage: gl_check.sh <out-dir>. Needs zig (ZIG overrides), a host C compiler
# (CC, default cc), i386 and host libGL, libEGL and Mesa (LIB32, default
# /usr/lib32) and a kernel that runs i386 programs. The context comes from
# EGL through its thunks, so this checks the EGL thunks too.
set -eu
out=${1:?usage: gl_check.sh <out-dir> [case ...]}
shift
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../../.." && pwd)
zig=${ZIG:-zig}
cc=${CC:-cc}
lib32=${LIB32:-/usr/lib32}
mkdir -p "$out"

if [ "$#" -eq 0 ]; then
    "$zig" cc -target x86-linux-gnu -O2 -o "$out/gl_native" "$here/gl_native.c" -ldl -Wl,-rpath,"$lib32"
fi
"$cc" -std=gnu11 -O2 -Wall -Wextra -Werror -I"$root/runtime/core/include" -I"$root/runtime/core" -o "$out/gl_harness" \
    "$here/gl_harness.c" "$here/../tg.c" "$root/runtime/core/finish.c" "$here/hostlib_stub.c" "$here/../gl_hand.c" "$here/../glx_hand.c" "$here/../egl_hand.c" "$root/runtime/gpuapi/gl/gen/i386/gl.c" "$root/runtime/gpuapi/egl/gen/i386/egl.c" -ldl -lpthread

vendor=
for d in /usr/share/glvnd/egl_vendor.d /etc/glvnd/egl_vendor.d; do
    for f in "$d"/*mesa*.json; do
        [ -f "$f" ] && vendor=$f && break 2
    done
done
[ -n "$vendor" ] || { echo "gl: no Mesa EGL vendor file" >&2; exit 1; }
run() {
    env __EGL_VENDOR_LIBRARY_FILENAMES="$vendor" EGL_PLATFORM=surfaceless \
        LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=llvmpipe MESA_SHADER_CACHE_DISABLE=1 "$@"
}
if [ "$#" -gt 0 ]; then
    status=0
    for case in "$@"; do
        run "$out/gl_harness" "$case" || status=1
    done
    exit "$status"
fi
run env LD_LIBRARY_PATH="$lib32" "$out/gl_native" > "$out/gl_native.txt"
run "$out/gl_harness" > "$out/gl_thunks.txt"
if cmp -s "$out/gl_native.txt" "$out/gl_thunks.txt"; then
    echo "gl: thunks match native i386 ($(wc -l < "$out/gl_native.txt") lines)"
else
    diff "$out/gl_native.txt" "$out/gl_thunks.txt" || true
    echo "gl: thunks differ from native i386" >&2
    exit 1
fi
# Every GL name of the table: the guest resolves through glXGetProcAddressARB
# and eglGetProcAddress each one the native i386 libraries offer; and debug
# output reaches the guest callback.
status=0
sed -n 's/^    "\(gl[A-Za-z0-9_]*\)",$/\1/p' "$root/runtime/gpuapi/gl/gen/i386/gl.c" | grep -v '^glX' > "$out/names.txt"
run env LD_LIBRARY_PATH="$lib32" "$out/gl_native" --offered "$out/names.txt" "$out/offered.txt"
if run "$out/gl_harness" --names "$out/offered.txt" > "$out/names-i386.txt"; then
    echo "gl: i386 $(tail -n 1 "$out/names-i386.txt")"
else
    grep '^NULL' "$out/names-i386.txt" | head -20
    echo "gl: i386 resolves fewer GL names than native" >&2
    status=1
fi
if run "$out/gl_harness" --debug-output > "$out/debug-i386.txt"; then
    echo "gl: i386 $(tail -n 1 "$out/debug-i386.txt")"
else
    cat "$out/debug-i386.txt"
    echo "gl: i386 debug output does not reach the guest callback" >&2
    status=1
fi
for case in --flush-invalid --map-contexts --debug-contexts; do
    run "$out/gl_harness" "$case" || status=1
done
exit $status
