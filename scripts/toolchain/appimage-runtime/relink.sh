#!/usr/bin/env bash
# Rebuild the already-patched libfuse source and link it with the published objects.
set -euo pipefail
if [[ $# != 5 ]]; then
    echo 'usage: relink.sh ARCH OBJECTS EDITED_FUSE_SOURCE PINNED_ZIG_DIR NEW_OUTPUT_DIR' >&2
    exit 2
fi
source "$(dirname -- "${BASH_SOURCE[0]}")/podman.sh"
arch=$1
case $arch in x86_64|aarch64) ;; *) exit 2 ;; esac
objects=$(realpath -e -- "$2")
edited=$(realpath -e -- "$3")
zig=$(realpath -e -- "$4")
mkdir -- "$5"
output=$(realpath -e -- "$5")
[[ -f $objects/runtime.o && -f $edited/lib/fuse_lowlevel.c && -x $zig/zig ]]
mkdir "$output/unused-inputs"
setup_podman "$output/podman"
in_container "$zig" "$output/unused-inputs" "$output" \
    -v "$objects:/original:ro" -v "$edited:/edited:ro" \
    "$IMAGE" /bin/sh /recipe/build-in-container.sh "$arch" fuse
