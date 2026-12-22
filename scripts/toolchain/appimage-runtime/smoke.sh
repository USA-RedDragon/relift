#!/usr/bin/env bash
# Test a real type-2 image without a FUSE device or binfmt registration.
set -euo pipefail
[[ $# == 3 ]] || { echo 'usage: smoke.sh RUNTIME ARCH NEW_TEST_DIRECTORY' >&2; exit 2; }
arch=$2
work=$3
if [[ ! -x $1 ]]; then
    printf 'No executable AppImage runtime: %s\n' "$1" >&2
    exit 1
fi
runtime=$(realpath -- "$1")
recipe=$(cd -- "$(dirname -- "$0")" && pwd -P)
mkdir -- "$work"
cd -- "$work"
export TMPDIR=$PWD
case $arch in
    x86_64) runner=() ;;
    aarch64)
        if ! command -v qemu-aarch64 >/dev/null; then
            echo 'SKIP aarch64 execution: qemu-aarch64 not installed' >&2
            exit 0
        fi
        runner=(qemu-aarch64)
        ;;
    *) exit 2 ;;
esac
for comp in gzip zstd; do
    base64 -d -- "$recipe/fixture-$comp.b64" > "$comp.squashfs"
    image=$PWD/$comp.AppImage
    cat "$runtime" "$comp.squashfs" > "$image"
    chmod +x "$image"
    if (( ${#runner[@]} )); then
        export TARGET_APPIMAGE=$image
    else
        unset TARGET_APPIMAGE
    fi
    [[ $(od -An -tx1 -j8 -N3 "$image" | tr -d ' \n') == 414902 ]]
    [[ $(od -An -tx1 -j1024 -N3 "$image" | tr -d ' \n') == 414902 ]]
    [[ $(od -An -tx1 -j2048 -N6 "$image" | tr -d ' \n') == 737461746963 ]]
    test "$("${runner[@]}" "$image" --appimage-offset)" = "$(stat -c %s "$runtime")"
    test "$("${runner[@]}" "$image" --appimage-extract-and-run "$comp")" = "relift AppImage $comp"
    printf 'PASS %s %s %s\n' "$arch" "$comp" "$(basename -- "$runtime")"
done
