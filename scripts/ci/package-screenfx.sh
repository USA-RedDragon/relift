#!/usr/bin/env bash
set -euo pipefail
root=$(realpath -- "$(dirname -- "$0")/../..")
source "$root/scripts/ci/sha256.sh"
tag=${1:?release tag required}
input=$(realpath -- "${2:?build output required}")
dist=$(python3 -c 'import os,sys; print(os.path.realpath(sys.argv[1]))' "${3:?distribution directory required}")
host=${4:-linux-x64}
case "$host" in
    linux-x64|linux-arm64|windows-x64|windows-arm64|macos-x64|macos-arm64|android-arm64|ios-arm64) ;;
    *) printf 'unsupported ScreenFX host: %s\n' "$host" >&2; exit 2 ;;
esac
version=$(<"$root/gpus/screenfx/RELEASE")
[[ $tag == "toolchain-rustlib-screenfx-v$version" ]]
(cd "$input" && ci_sha256 --check --strict SHA256SUMS)
cmp "$input/screenfx-NOTICES.txt" "$root/gpus/screenfx/NOTICE"
mkdir -- "$dist"
python3 -IB - "$input/librelift_screenfx.a" <<'PY' | zstd -q -o "$dist/toolchain-rustlib-screenfx-$host.tar.zst"
import sys
import tarfile
with tarfile.open(fileobj=sys.stdout.buffer, mode="w|", format=tarfile.USTAR_FORMAT) as archive:
    entry = archive.gettarinfo(sys.argv[1], "librelift_screenfx.a")
    entry.mtime = entry.uid = entry.gid = 0
    entry.uname = entry.gname = ""
    entry.mode = 0o644
    with open(sys.argv[1], "rb") as contents:
        archive.addfile(entry, contents)
PY
install -m 644 "$input/screenfx-NOTICES.txt" "$dist/rustlib-screenfx-LICENSE.txt"
python3 -IB "$root/scripts/ci/release_manifest.py" --tag "$tag" --dir "$dist" \
  --github-base "https://github.com/${GITHUB_REPOSITORY:?}/releases/download" --mirror-base "${MIRROR_BASE:?}"