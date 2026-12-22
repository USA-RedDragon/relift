#!/bin/sh
# Run in the pinned container from the architecture's exported object directory.
# Set FUSE_ARCHIVE to substitute a rebuilt static libfuse.
set -eu
arch=${1:?architecture required}
out=${2:?output filename required}
case $arch in
    x86_64) emulation=elf_x86_64 ; set -- ;;
    aarch64) emulation=aarch64linux ; set -- lib/libzig-compiler-rt.a ;;
    *) exit 2 ;;
esac
# Link with LLD directly: zig cc -static-pie -nostdlib silently emits ET_EXEC.
/zig/zig ld.lld -m "$emulation" -static -pie --no-dynamic-linker --build-id=none --gc-sections -s \
    -T data_sections.ld -o "$out" musl/rcrt1.o musl/crti.o runtime.o \
    --start-group lib/libsquashfuse.a "${FUSE_ARCHIVE:-lib/libfuse3.a}" \
    lib/libzstd.a lib/libz.a lib/libmimalloc.a musl/libc.a "$@" --end-group \
    musl/crtn.o
# Classic identification bytes live in ELF e_ident padding; write after linking.
printf 'AI\002' | dd of="$out" bs=1 seek=8 conv=notrunc status=none
