#!/bin/sh
# Builds the 64-bit OpenGL scenario natively (the oracle, against the
# system's libGL and libEGL) and on the host through the generated GL and
# EGL thunks, once with the registers and stack of an x86-64 guest and once
# with those of an AArch64 guest; runs them on Mesa's llvmpipe and compares
# the reports and the frames byte for byte.
#
# Usage: gl64_check.sh <out-dir>. Needs a host C compiler (CC, default cc),
# libGL, libEGL and Mesa on an x86-64 host.
set -eu
out=${1:?usage: gl64_check.sh <out-dir> [case ...]}
shift
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../../.." && pwd)
cc=${CC:-cc}
mkdir -p "$out"

flags="-std=gnu11 -O2 -Wall -Wextra -Werror -I$root/runtime/core/include -I$root/runtime/core"
if [ "$#" -eq 0 ]; then
    $cc $flags -o "$out/gl64_native" "$here/gl64_native.c" -ldl -lm
fi
for arch in x86_64 aarch64; do
    if [ "$arch" = x86_64 ]; then
        def=-DTG64_X64
        inc="-I$root/runtime/cpus/x64/include"
        archc=arch_x64.c
    else
        def=
        inc="-mcx16 -I$root/runtime/cpus/arm64/include"
        archc=arch_a64.c
    fi
    $cc $flags $def $inc -o "$out/gl64_harness_$arch" \
        "$here/gl64_harness.c" "$here/../tg64.c" "$root/runtime/core/finish.c" "$here/../$archc" "$here/hostlib_stub.c" "$here/../gl_hand.c" "$here/../egl_hand.c" "$here/../present.c" \
        "$root/runtime/gpuapi/gl/gen/$arch/gl.c" "$root/runtime/gpuapi/egl/gen/$arch/egl.c" -ldl -lpthread -lm
done

vendor=
for d in /usr/share/glvnd/egl_vendor.d /etc/glvnd/egl_vendor.d; do
    for f in "$d"/*mesa*.json; do
        [ -f "$f" ] && vendor=$f && break 2
    done
done
[ -n "$vendor" ] || { echo "gl64: no Mesa EGL vendor file" >&2; exit 1; }
run() {
    env __EGL_VENDOR_LIBRARY_FILENAMES="$vendor" EGL_PLATFORM=surfaceless \
        LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=llvmpipe MESA_SHADER_CACHE_DISABLE=1 "$@"
}
if [ "$#" -gt 0 ]; then
    status=0
    for arch in x86_64 aarch64; do
        for case in "$@"; do
            printf '%s %s\n' "$arch" "$case"
            run "$out/gl64_harness_$arch" "$case" || status=1
        done
    done
    exit "$status"
fi
run "$out/gl64_native" "$out/native.ppm" > "$out/native.txt"
status=0
for arch in x86_64 aarch64; do
    run "$out/gl64_harness_$arch" "$out/$arch.ppm" > "$out/$arch.txt"
    if cmp -s "$out/native.txt" "$out/$arch.txt" && cmp -s "$out/native.ppm" "$out/$arch.ppm"; then
        echo "gl64: $arch thunks match native x86-64 ($(wc -l < "$out/native.txt") lines, frame $(cksum < "$out/native.ppm" | cut -d' ' -f1))"
    else
        diff "$out/native.txt" "$out/$arch.txt" || true
        echo "gl64: $arch thunks differ from native x86-64" >&2
        status=1
    fi
done
# Every GL name of the table: the guest resolves through glXGetProcAddressARB and
# eglGetProcAddress each one the native libraries offer; and debug output reaches
# the guest callback.
sed -n 's/^    {"\(gl[A-Za-z0-9_]*\)", tgt*h*_.*/\1/p' "$root/runtime/gpuapi/gl/gen/x86_64/gl.c" | grep -v '^glX' > "$out/names.txt"
run "$out/gl64_native" --offered "$out/names.txt" "$out/offered.txt"
sed -n 's/^    {"\(egl[A-Za-z0-9_]*\)", tgt*h*_.*/\1/p' "$root/runtime/gpuapi/egl/gen/x86_64/egl.c" | sort -u > "$out/egl-names.txt"
run "$out/gl64_native" --egl-offered "$out/egl-names.txt" "$out/egl-offered.txt"
for arch in x86_64 aarch64; do
    if run "$out/gl64_harness_$arch" --names "$out/offered.txt" > "$out/names-$arch.txt"; then
        echo "gl64: $arch $(tail -1 "$out/names-$arch.txt")"
    else
        grep '^NULL' "$out/names-$arch.txt" | head -20
        echo "gl64: $arch resolves fewer GL names than native" >&2
        status=1
    fi
    if run "$out/gl64_harness_$arch" --errno > "$out/errno-$arch.txt"; then
        echo "gl64: $arch $(tail -n 1 "$out/errno-$arch.txt")"
    else
        tail -n 1 "$out/errno-$arch.txt"
        echo "gl64: $arch the host errno does not reach the guest's" >&2
        status=1
    fi
    if run "$out/gl64_harness_$arch" --egl-names "$out/egl-offered.txt" > "$out/eglnames-$arch.txt" &&
        run "$out/gl64_harness_$arch" --egl-extensions > "$out/eglext-$arch.txt"; then
        echo "gl64: $arch $(tail -n 1 "$out/eglnames-$arch.txt"); $(tail -n 1 "$out/eglext-$arch.txt")"
    else
        grep '^NULL' "$out/eglnames-$arch.txt" | head -20
        tail -n 3 "$out/eglext-$arch.txt" 2>/dev/null
        echo "gl64: $arch the EGL extensions do not reach the guest" >&2
        status=1
    fi
    if run "$out/gl64_harness_$arch" --window-size > "$out/wsize-$arch.txt"; then
        echo "gl64: $arch $(tail -1 "$out/wsize-$arch.txt")"
    else
        cat "$out/wsize-$arch.txt"
        echo "gl64: $arch a window surface does not take its X window's size" >&2
        status=1
    fi
    if run "$out/gl64_harness_$arch" --debug-output > "$out/debug-$arch.txt"; then
        echo "gl64: $arch $(cat "$out/debug-$arch.txt")"
    else
        cat "$out/debug-$arch.txt"
        echo "gl64: $arch debug output does not reach the guest callback" >&2
        status=1
    fi
    for case in --fallback-size --flush-invalid --map-contexts --debug-contexts --swap-readback --swap-destroyed-context --swap-destroyed-read-surface; do
        run "$out/gl64_harness_$arch" "$case" || status=1
    done
done
exit $status
