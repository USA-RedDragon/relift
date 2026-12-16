#!/usr/bin/env bash
# Assemble one component release in a clean tag checkout on Linux. No publishing.
#   release-components.sh cli TAG DIR           DIR already holds the six relift-* executables
#   release-components.sh runtime TAG DIR       writes DIR/runtime-<guest>.tar.zst (guest is in TAG)
# Both write DIR/manifest.json (every asset's size and sha256, the ABI) and
# DIR/SHA256SUMS, then check them against the files.
set -euo pipefail
mode=${1:?usage: release-components.sh cli|runtime TAG OUTPUT-DIRECTORY}
tag=${2:?usage: release-components.sh cli|runtime TAG OUTPUT-DIRECTORY}
out=${3:?usage: release-components.sh cli|runtime TAG OUTPUT-DIRECTORY}
root=$(cd "$(dirname "$0")/../.." && pwd)
abi_header=$root/runtime/core/include/relift/abi_core.h
# Every asset lists GitHub's address first; MIRROR_BASE (an https address, set once a mirror
# exists) adds the mirror's address second.
base=${GITHUB_SERVER_URL:-https://github.com}/${GITHUB_REPOSITORY:-USA-RedDragon/relift}/releases/download
mirror=(); if [ -n "${MIRROR_BASE:-}" ]; then mirror=(--mirror-base "$MIRROR_BASE"); fi
manifest() { python3 -I "$root/scripts/ci/release_manifest.py" --tag "$tag" --dir "$out" --abi-header "$abi_header" --github-base "$base" "${mirror[@]}" "$@"; }

case $mode in
  cli)
    [[ $tag =~ ^cli-v ]] || { echo "a cli release needs a cli-v tag, got $tag" >&2; exit 1; }
    for host in linux-x64 linux-arm64 windows-x64 windows-arm64 macos-x64 macos-arm64; do
      exe=relift-$host
      if [[ $host == windows-* ]]; then exe+=.exe; fi
      test -s "$out/$exe" || { echo "missing $exe" >&2; exit 1; }
    done
    manifest --require-all-hosts
    ;;
  runtime)
    [[ $tag =~ ^runtime-([a-z0-9]+)-v ]] || { echo "a runtime release needs a runtime-<guest>-v tag, got $tag" >&2; exit 1; }
    guest=${BASH_REMATCH[1]}
    # The runtime is source, not a prelinked library, so one archive serves
    # every host. Only include tracked files, never build outputs.
    paths=(LICENSE runtime/assets runtime/core runtime/cpus runtime/gpuapi
           runtime/host runtime/third_party "runtime/guests/$guest")
    targets=(linux-x64 linux-arm64 windows-x64 windows-arm64 macos-x64 macos-arm64)
    case $guest in
      gb) paths+=(guests/gb/devices) ;;
      switch|linux|macos|windows)
        # The translator and runtime code libraries inherit workspace manifests.
        paths+=(Cargo.toml Cargo.lock rust-toolchain.toml core cpus gpus guests override relift testguest)
        ;;
      gba|nds|n64|sms) ;;
      gc)
        paths+=(Cargo.toml Cargo.lock rust-toolchain.toml core cpus gpus guests override relift testguest runtime/Makefile)
        ;;
      *) echo "unknown guest $guest" >&2; exit 1 ;;
    esac
    case $guest in
      gb|gba|nds|n64|sms|switch) targets+=(android-arm64 android-x64 ios-arm64 ios-sim-arm64) ;;
    esac
    test -d "$root/runtime/guests/$guest" || { echo "no runtime/guests/$guest" >&2; exit 1; }
    mkdir -p "$out"
    archive=$out/runtime-$guest.tar.zst
    list=$(mktemp -p "${RUNNER_TEMP:-$out}")
    (cd "$root" && git ls-files -z -- "${paths[@]}" ':!runtime/**/tests/**' ':!runtime/**/devtests/**' |
      tar --null --no-recursion --files-from=- --format=pax --pax-option=delete=atime,delete=ctime,exthdr.name=%d/PaxHeaders/%f --mtime=@0 --owner=0 --group=0 -cf - |
      zstd -q -T2 -3 -o "$archive")
    tar --zstd -tf "$archive" > "$list"
    grep -Fxq runtime/core/core.h "$list"
    grep -q "^runtime/guests/$guest/" "$list"
    rm -f "$list"
    args=(); for t in "${targets[@]}"; do args+=(--target "$t"); done
    manifest "${args[@]}"
    ;;
  *) echo "usage: release-components.sh cli|runtime TAG OUTPUT-DIRECTORY" >&2; exit 2 ;;
esac
cd "$out"
sha256sum --check --quiet SHA256SUMS
