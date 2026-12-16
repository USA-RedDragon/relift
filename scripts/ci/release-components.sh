#!/usr/bin/env bash
# Assemble the source archives and checksums in a clean tag checkout on Linux.
# The CLI artifacts are already in the output directory. No publishing here.
set -euo pipefail
out=${1:?usage: release-components.sh OUTPUT-DIRECTORY}
hosts=(linux-x64 linux-arm64 windows-x64 windows-arm64 macos-x64 macos-arm64)
only=
if [[ $# == 3 && $2 == --runtime-only ]]; then
  only=${3:?missing guest}
elif [[ $# != 1 ]]; then
  exit 2
fi
for host in "${hosts[@]}"; do
  [[ -z $only ]] || break
  exe=relift-$host
  if [[ $host == windows-* ]]; then exe+=.exe; fi
  test -s "$out/$exe" || { echo "missing $exe" >&2; exit 1; }
done

# The runtime is source, not a prelinked library. A guest's source tarball is
# identical on all its hosts. Only include tracked files, never build outputs.
for guest in gb gba nds n64 sms gc switch linux macos windows; do
  [[ -z $only || $only == "$guest" ]] || continue
  paths=(LICENSE runtime/assets runtime/core runtime/cpus runtime/gpuapi
         runtime/host runtime/third_party "runtime/guests/$guest")
  targets=("${hosts[@]}")
  case $guest in
    gb) paths+=(guests/gb/devices) ;;
    gc|switch|linux|macos|windows)
      # The translator and runtime code libraries inherit workspace manifests.
      paths+=(Cargo.toml Cargo.lock rust-toolchain.toml core cpus gpus guests override relift testguest)
      ;;
  esac
  case $guest in
    gc) paths+=(runtime/Makefile) ;;
    gb|gba|nds|n64|sms|switch) targets+=(android-arm64 android-x64 ios-arm64 ios-sim-arm64) ;;
  esac
  archive="$RUNNER_TEMP/runtime-$guest.tar.zst"
  git ls-files -z -- "${paths[@]}" ':!runtime/**/tests/**' ':!runtime/**/devtests/**' |
    tar --null --no-recursion --files-from=- --format=pax --pax-option=delete=atime,delete=ctime,exthdr.name=%d/PaxHeaders/%f --mtime=@0 --owner=0 --group=0 -cf - |
    zstd -q -T2 -3 -o "$archive"
  tar --zstd -tf "$archive" > "$RUNNER_TEMP/archive-list"
  grep -Fxq runtime/core/core.h "$RUNNER_TEMP/archive-list"
  grep -q "^runtime/guests/$guest/" "$RUNNER_TEMP/archive-list"
  for host in "${targets[@]}"; do
    cp "$archive" "$out/runtime-$guest-$host.tar.zst"
  done
done
if [[ -n $only ]]; then
  test -s "$out/runtime-$only-linux-x64.tar.zst"
  exit
fi
cd "$out"
sha256sum relift-* runtime-*.tar.zst > SHA256SUMS
sha256sum --check --quiet SHA256SUMS
