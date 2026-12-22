#!/usr/bin/env bash
# Prove the recipient can modify, recompile and replace the published libfuse.
set -euo pipefail
[[ $# == 6 ]]
recipe=$1
arch=$2
runtime=$3
objects=$4
zig=$5
work=$6
mkdir -- "$work"
mkdir -- "$work/edit"
tar -xf "$work/../kit/source/fuse-3.15.0.tar.xz" -C "$work/edit"
fuse=$work/edit/fuse-3.15.0
# Avoid relying on a host patch version: the first clean build saved the exact
# patched mount.c that the release recipe actually compiled.
cp -- "$work/../kit/source/libfuse-AppImage-mount.c" "$fuse/lib/mount.c"
bash "$recipe/relink.sh" "$arch" "$objects" "$fuse" "$zig" "$work/original"
cmp "$runtime" "$work/original/runtime-$arch"
python3 -IB - "$fuse/lib/fuse_lowlevel.c" <<'PY'
from pathlib import Path
import sys
p = Path(sys.argv[1])
body = p.read_bytes()
needle = b'FUSE library version: %s\\n'
assert body.count(needle) == 1
p.write_bytes(body.replace(needle, b'FUSE library version (relift relink proof): %s\\n'))
PY
bash "$recipe/relink.sh" "$arch" "$objects" "$fuse" "$zig" "$work/modified"
modified=$work/modified/runtime-$arch
if cmp -s "$runtime" "$modified"; then
    echo 'The modified libfuse did not change the linked stub' >&2
    exit 1
fi
grep -aqF 'FUSE library version (relift relink proof): %s' "$modified"
bash "$recipe/smoke.sh" "$modified" "$arch" "$work/smoke"
printf 'PASS %s published objects relink byte-identically; source modification reaches working stub\n' "$arch"
