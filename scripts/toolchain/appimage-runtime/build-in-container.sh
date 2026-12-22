#!/bin/sh
# Invoked only by the rootless, networkless builder. /build is an empty mount.
set -eu
umask 022
ulimit -c 0
ulimit -v 4194304
export LC_ALL=C TZ=UTC TMPDIR=/build/temp HOME=/build/home
export ZIG_GLOBAL_CACHE_DIR=/build/cache/global ZIG_LOCAL_CACHE_DIR=/build/cache/local
. /recipe/pins.env
export SOURCE_DATE_EPOCH
mkdir -p "$TMPDIR" "$HOME"
arch=${1:?architecture required}
case $arch in
    x86_64) arch_flags= ;;
    aarch64) arch_flags=-mno-outline-atomics ;;
    *) exit 2 ;;
esac
mode=${2:-full}
work=/build/work
out=/build/objects
fuse=$work/fuse-3.15.0
sqfs=$work/squashfuse-0.5.2
runtime=$work/type2-runtime-20251108/src/runtime
sysroot=$out/headers
mkdir -p "$work" "$out"
export PATH=/inputs/apk/host/usr/bin:/zig:/usr/bin:/bin
export LD_LIBRARY_PATH=/inputs/apk/host/usr/lib
base_flags="-mcpu=baseline -fPIC $arch_flags -ffile-prefix-map=/build=/usr/src/relift-appimage -fdebug-prefix-map=/build=/usr/src/relift-appimage"
# Shell splitting is intentional: base_flags contains independent fixed flags.
cc() {
    zig cc -target "$arch-linux-musl" $base_flags -isystem "$sysroot" \
        -D_GNU_SOURCE= -D_FILE_OFFSET_BITS=64 -Os -Werror=date-time \
        -ffunction-sections -fdata-sections -fno-stack-protector "$@"
}
archive() {
    name=$1
    shift
    zig ar rcsD "$out/lib/$name.a" "$@"
}
fuse_objects() {
    mkdir -p "$out/lib" "$out/libfuse-objects"
    for src in fuse fuse_loop fuse_loop_mt fuse_lowlevel fuse_opt fuse_signals buffer \
        cuse_lowlevel helper modules/subdir mount_util fuse_log compat mount modules/iconv; do
        cc -std=gnu11 -fno-strict-aliasing -D_REENTRANT -DFUSE_USE_VERSION=312 \
            -DHAVE_LIBFUSE_PRIVATE_CONFIG_H -DFUSERMOUNT_DIR='"/usr/bin"' \
            -I/recipe -I"$fuse/include" -I"$fuse/lib" \
            -c "$fuse/lib/$src.c" -o "$out/libfuse-objects/${src##*/}.o"
    done
    archive libfuse3 "$out/libfuse-objects/"*.o
}

if [ "$mode" = fuse ]; then
    # /edited is the already-patched source tree, supplied and edited by the user.
    ln -s /edited "$fuse"
    ln -s /original/headers "$sysroot"
    fuse_objects
    cd /original
    FUSE_ARCHIVE=$out/lib/libfuse3.a /bin/sh /recipe/link.sh "$arch" "/build/runtime-$arch"
    exit 0
fi
[ "$mode" = full ]
cd "$work"
for name in type2-runtime-20251108 squashfuse-0.5.2 musl-1.2.5 zlib-1.3.1 zstd-1.5.6; do
    tar -xzf "/inputs/source/$name.tar.gz"
done
xzcat /inputs/source/fuse-3.15.0.tar.xz | tar -xf -
patch --batch --fuzz=0 -d "$fuse" -p1 < "$runtime/../../patches/libfuse/mount.c.diff"

# Alpine retired these exact musl binaries from the public package repository.
# Build the r9 source (all APKBUILD patches, in order), using our cross compiler.
(
    cd musl-1.2.5
    for name in handle-aux-at_base isatty-glibc-align ldso-fix-non-functional-fix-to-early-dynamic-PAGE_SI \
        loongarch64-Add-lsx-and-lasx-vector-structure-defini loongarch64-add-TLSDESC-support \
        loongarch64-add-fpu-and-simd-context-to-signal.h loongarch64-add-bits-hwcap.h CVE-2025-26519; do
        patch --batch --fuzz=0 -p1 < "/inputs/source/alpine/main/musl/$name.patch"
    done
    printf '1.2.5\n' > VERSION
    CC="zig cc -target $arch-linux-musl $base_flags" AR='zig ar' RANLIB='zig ranlib' \
        CFLAGS='-Werror=date-time' ./configure --target="$arch-linux-musl" --prefix=/usr --disable-shared
    make -s -j1 AR='zig ar' RANLIB='zig ranlib' DESTDIR="$work/musl-installed" install
)
mkdir -p "$sysroot" "$out/musl" "$out/lib"
cp -R "$work/musl-installed/usr/include/." "$sysroot/"
for file in libc.a rcrt1.o crti.o crtn.o; do
    cp "$work/musl-installed/usr/lib/$file" "$out/musl/"
done
cp -R "/inputs/apk/$arch/usr/include/." "$sysroot/"
cp "/inputs/apk/$arch/usr/lib/libmimalloc-secure.a" "$out/lib/libmimalloc.a"
if [ "$arch" = aarch64 ]; then
    # aarch64 musl's Quad long double needs Zig's compiler runtime helpers.
    zig build-lib -target aarch64-linux-musl -mcpu=baseline -O ReleaseSmall \
        -fPIC -fcompiler-rt "-femit-bin=$out/lib/libzig-compiler-rt.a" /zig/lib/compiler_rt.zig
fi
fuse_objects

zlib=$work/zlib-1.3.1
zstd=$work/zstd-1.5.6/lib
mkdir zlib-obj zstd-obj squashfuse-obj
for src in adler32 compress crc32 deflate gzclose gzlib gzread gzwrite infback \
    inffast inflate inftrees trees uncompr zutil; do
    cc -std=gnu11 -DHAVE_UNISTD_H -c "$zlib/$src.c" -o "zlib-obj/$src.o"
done
archive libz zlib-obj/*.o
# SquashFS only needs Zstd decompression. Don't compile optional platform ASM.
for src in "$zstd"/common/*.c "$zstd"/decompress/*.c; do
    cc -std=gnu11 -DZSTD_DISABLE_ASM=1 -c "$src" -o "zstd-obj/$(basename "${src%.c}").o"
done
archive libzstd zstd-obj/*.o

cp /recipe/squashfuse_config.h "$sqfs/config.h"
(cd "$sqfs"; sh gen_swap.sh squashfs_fs.h)
for src in swap cache table dir file fs decompress xattr hash stack traverse util \
    nonstd-pread nonstd-stat cache_mt fuseprivate nonstd-makedev nonstd-enoattr stat \
    ll ll_inode nonstd-daemon; do
    cc -std=gnu11 -I"$fuse/include" -I/recipe -I"$zlib" -I"$zstd" \
        -c "$sqfs/$src.c" -o "squashfuse-obj/$src.o"
done
archive libsquashfuse squashfuse-obj/*.o
ln -s "$sqfs" "$work/squashfuse"
cc -std=gnu99 -I"$work" -I"$fuse/include" -I/recipe \
    -DGIT_COMMIT='"relift type2 20251108-r2 (AppImage dd6cebe)"' \
    -c "$runtime/runtime.c" -o "$out/runtime.o"

# LLD needs an existing anchor and a power-of-two alignment. Put the
# markers before dynamic metadata so they retain upstream's actual file
# offsets, 0x400 and 0x800, with no PT_INTERP in this static PIE.
sed -e 's/INSERT AFTER \.interp;/INSERT BEFORE .dynsym;/' \
    -e 's/\.static : ALIGN(0x404)/.static : ALIGN(0x800)/' \
    "$runtime/data_sections.ld" > "$out/data_sections.ld"
cd "$out"
/bin/sh /recipe/link.sh "$arch" "/build/runtime-$arch"
