#!/usr/bin/env bash
# Two clean cross builds, AppImage execution, and replacement-libfuse proof.
set -euo pipefail
[[ $# == 1 ]] || { echo 'usage: verify.sh NEW_RELEASE_DIRECTORY' >&2; exit 2; }
source "$(dirname -- "${BASH_SOURCE[0]}")/podman.sh"
repo=$(cd "$recipe/../../.." && pwd -P)
licenses=$repo/relift/licenses/appimage-runtime
umask 022
export LC_ALL=C TZ=UTC
mkdir -- "$1"
release=$(realpath -e -- "$1")
work=$(mktemp -d -- "$release/.build.XXXXXXXX")
cleanup() {
    if [[ ${APPIMAGE_KEEP_WORK:-0} == 1 ]]; then
        printf 'Build evidence: %s\n' "$work" >&2
    else
        rm -rf -- "$work"
    fi
}
trap cleanup EXIT
setup_podman "$work/podman"
inputs=$work/inputs
python3 -IB "$recipe/fetch-inputs.py" "$inputs" "$ZIG_VERSION" "$ZIG_SHA256"
zig=$inputs/zig-x86_64-linux-$ZIG_VERSION
kit=$work/kit
mkdir -p "$kit/recipe" "$kit/objects"
# Pin the actual compiler support source and license from the verified Zig archive;
# this is Zig's implementation, not GCC or LLVM compiler-rt.
cp -a -- "$inputs/source" "$kit/"
mkdir "$kit/source/zig"
cp -a -- "$zig/LICENSE" "$zig/lib/compiler_rt.zig" "$zig/lib/compiler_rt" "$zig/lib/std" "$kit/source/zig/"
cmp -- "$kit/source/zig/LICENSE" "$licenses/zig-LICENSE"
# Only transfer target APKs; the make and patch binaries are build tools, not
# part of the linked work. Their exact package hashes stay in apks.lock.
mkdir -p "$kit/apks/"{x86_64,aarch64}
for arch in x86_64 aarch64; do
    cp -- "$inputs/apks/$arch/"mimalloc2-dev-*.apk "$kit/apks/$arch/"
done
cp -- "$licenses/manifest.json" "$licenses/appimage-runtime-NOTICES.txt" "$kit/"
cp -- "$recipe/RELINK.md" "$kit/"
for file in pins.env apks.lock podman.sh build-in-container.sh link.sh relink.sh \
    smoke.sh fixture-gzip.b64 fixture-zstd.b64 \
    fuse_config.h libfuse_config.h squashfuse_config.h; do
    cp -- "$recipe/$file" "$kit/recipe/"
done
for arch in x86_64 aarch64; do
    for run in a b; do
        build=$work/$arch-$run
        mkdir -- "$build"
        in_container "$zig" "$inputs" "$build" "$IMAGE" /bin/sh /recipe/build-in-container.sh "$arch"
        sha256sum -- "$build/runtime-$arch"
        if [[ $run == a ]]; then
            cp -- "$build/runtime-$arch" "$release/"
            mv -- "$build/objects" "$kit/objects/$arch"
            cp -- "$build/work/fuse-3.15.0/lib/mount.c" "$kit/source/libfuse-AppImage-mount.c"
        else
            cmp -- "$release/runtime-$arch" "$build/runtime-$arch"
        fi
        rm -rf -- "$build"
    done
    bash "$recipe/smoke.sh" "$release/runtime-$arch" "$arch" "$work/smoke-$arch"
    bash "$recipe/test-relink.sh" "$kit/recipe" "$arch" "$release/runtime-$arch" \
        "$kit/objects/$arch" "$zig" "$work/relink-$arch"
done
(cd "$release" && sha256sum --check --strict "$recipe/SHA256SUMS")
cp -- "$inputs/source/type2-runtime-20251108.tar.gz" "$release/"
cp -- "$licenses/appimage-runtime-NOTICES.txt" "$release/"
# GNU tar's stable member ordering, mode/owner/mtime normalization, then gzip -n.
export SOURCE_DATE_EPOCH
(
    cd "$kit"
    tar --sort=name --mtime="@$SOURCE_DATE_EPOCH" --owner=0 --group=0 --numeric-owner \
        --mode='u+rwX,go+rX,go-w' --format=gnu -cf - .
) | gzip -n > "$release/appimage-runtime-20251108-relink.tar.gz"
(
    cd "$release"
    sha256sum -- runtime-x86_64 runtime-aarch64 type2-runtime-20251108.tar.gz \
        appimage-runtime-20251108-relink.tar.gz appimage-runtime-NOTICES.txt > SHA256SUMS
    sha256sum --check --strict SHA256SUMS
)
