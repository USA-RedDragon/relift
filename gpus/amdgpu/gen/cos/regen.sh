#!/usr/bin/env bash
set -eu
here=$(cd -- "$(dirname -- "$0")" && pwd)
if [[ $# != 2 ]]; then
    printf 'usage: %s /dev/dri/renderDNNN output-directory\n' "$0" >&2
    exit 2
fi
dev=$1
mkdir -p -- "$2"
out=$(cd -- "$2" && pwd)
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
cd "$work"
llvm-mc -triple=amdgcn -mcpu=gfx1036 -mattr=+wavefrontsize64 -filetype=obj "$here/probe.s" -o probe.o
llvm-objcopy --dump-section .text=probe.bin probe.o
test "$(wc -c < probe.bin)" = 512
cc -O3 -Wall -Wextra -Werror -DCODE_BYTES=512 "$here/driver.c" -o driver $(pkg-config --cflags --libs libdrm_amdgpu)
./driver "$dev" 13c0 0 0 1024
printf '%s  %s\n' 076bb9f3e0d91339bbefe18496976fe056dba3b484e679671cd2373c891a9980 canonical-delta.bin | sha256sum -c
gzip -1n canonical-delta.bin
python3 -I "$here/pack.py" canonical-delta.bin.gz cos-packed.bin
printf '%s  %s\n' 4cb85f4cb6294b8ea5081566c6b6132ff2ab59eb03a6a67c7646e23f3e921c9e cos-packed.bin | sha256sum -c
zstd -19 -q cos-packed.bin -o "$out/cos-table.zst"
python3 -I "$here/fixture.py" canonical-delta.bin.gz "$out/compute_cos_words.inc"
gzip -dc canonical-delta.bin.gz > canonical-delta.bin
cc -std=c11 -O3 -Wall -Wextra -Werror "$here/verify.c" -o verify
./verify cos-packed.bin canonical-delta.bin
sha256sum "$out/cos-table.zst" "$out/compute_cos_words.inc"
