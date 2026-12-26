#!/bin/sh
set -eu
if [ $# -ne 1 ]; then
    echo "usage: cpus/ppc/tests/prog/build.sh OUT_DIR" >&2
    exit 2
fi
here=$(dirname "$0")
out=$1
mkdir -p "$out"
for t in ppc32:powerpc-unknown-linux-gnu ppc64:powerpc64-unknown-linux-gnu; do
    name=${t%%:*}
    triple=${t#*:}
    abi=
    if [ "$name" = ppc64 ]; then
        abi=-mabi=elfv2
    fi
    clang --target="$triple" $abi -O2 -ffreestanding -fno-builtin -fno-pic -fno-stack-protector -mno-altivec -fno-vectorize -fno-slp-vectorize \
        -nostdlib -static -fuse-ld=lld -Wl,--image-base=0x10000000 -Wl,-e,_start \
        -o "$out/kat-$name" "$here/start.S" "$here/kat.c"
    clang --target="$triple" $abi -O2 -ffreestanding -fno-builtin -fno-pic -fno-stack-protector -mno-altivec -fno-vectorize -fno-slp-vectorize \
        -nostdlib -static -fuse-ld=lld -Wl,--image-base=0x10000000 -Wl,-e,_start \
        -o "$out/gpr-$name" "$here/start.S" "$here/gpr.c"
    wide=
    if [ "$name" = ppc64 ]; then
        wide=-DWIDE
    fi
    clang --target="$triple" $abi $wide -O2 -ffreestanding -fno-builtin -fno-pic -fno-stack-protector -mno-altivec -fno-vectorize -fno-slp-vectorize \
        -nostdlib -static -fuse-ld=lld -Wl,--image-base=0x10000000 -Wl,-e,_start \
        -o "$out/fp-$name" "$here/start.S" "$here/fp.c"
done
clang --target=powerpc64-unknown-linux-gnu -mabi=elfv2 -mcpu=970 -maltivec -O2 -ffreestanding -fno-builtin -fno-pic -fno-stack-protector -fno-vectorize -fno-slp-vectorize \
    -nostdlib -static -fuse-ld=lld -Wl,--image-base=0x10000000 -Wl,-e,_start \
    -o "$out/vmx-ppc64" "$here/start.S" "$here/vmx.c"
clang --target=powerpc64-unknown-linux-gnu -mabi=elfv2 -mcpu=970 -maltivec -O2 -ffreestanding -fno-builtin -fno-pic -fno-stack-protector -fno-vectorize -fno-slp-vectorize \
    -nostdlib -static -fuse-ld=lld -Wl,--image-base=0x10000000 -Wl,-e,_start \
    -o "$out/vmxfp-ppc64" "$here/start.S" "$here/vmxfp.c"
for c in vmx vmxfp; do
    clang --target=powerpc-unknown-linux-gnu -mcpu=7400 -maltivec -O2 -ffreestanding -fno-builtin -fno-pic -fno-stack-protector -fno-vectorize -fno-slp-vectorize \
        -nostdlib -static -fuse-ld=lld -Wl,--image-base=0x10000000 -Wl,-e,_start \
        -o "$out/$c-ppc32" "$here/start.S" "$here/$c.c"
done
# A position-independent build of gpr.c for the ELF reader's tests: its
# dynamic section and R_PPC_RELATIVE entries are big-endian. start.S does not
# relocate itself, so this file is read, never run.
clang --target=powerpc-unknown-linux-gnu -O2 -ffreestanding -fno-builtin -fPIE -fno-stack-protector -mno-altivec \
    -nostdlib -static-pie -fuse-ld=lld -Wl,-e,_start \
    -o "$out/gpr-ppc32-pie" "$here/start.S" "$here/gpr.c"
