#!/bin/sh
set -eu
if [ $# -ne 1 ]; then
    echo "usage: guests/xbox360/guest/tests/prog/build.sh OUT_DIR" >&2
    exit 2
fi
here=$(dirname "$0")
out=$1
mkdir -p "$out"
flags="--target=powerpc64-unknown-linux-gnu -mabi=elfv2 -O2 -ffreestanding -fno-builtin -fno-pic -fno-stack-protector -mno-altivec -fno-vectorize -fno-slp-vectorize -nostdlib -static -fuse-ld=lld -Wl,-e,_start"
clang $flags -DXEX -Wl,--image-base=0x82001000 -Wl,-z,max-page-size=0x1000 \
    -o "$out/hello-xex.elf" "$here/start.S" "$here/helpers.S" "$here/hello.c" -Wa,-mcpu=970
clang $flags -Wl,--image-base=0x10000000 -Wl,-z,max-page-size=0x1000 \
    -o "$out/hello-linux.elf" "$here/start.S" "$here/helpers.S" "$here/hello.c" -Wa,-mcpu=970
