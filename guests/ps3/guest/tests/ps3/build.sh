#!/bin/sh
# Builds the PS3 end-to-end program: the SDK sample hello-spu-simd (PPU
# main.c and SPU main.cpp, unmodified) with the PS3 toolchain, plus rl_out.c
# (its printf into a file). Gives the PPU ELF the host test lifts and the
# SELF and pkg for the console.
#   PS3DEV=<ps3dev> PS3DK=<PSL1GHT install> SAMPLES=<ps3dk/samples/spu> \
#   INC_SPU=<ps3dk/sdk/include-spu> OUT=<dir> build.sh
# Set ELF_ONLY=1 to stop at the linked, stripped PPU ELF used by the host tests.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
: "${PS3DEV:?}" "${PS3DK:?}" "${SAMPLES:?}" "${INC_SPU:?}" "${OUT:?}"
PS3DEV=$(cd "$PS3DEV" && pwd)
PS3DK=$(cd "$PS3DK" && pwd)
name=hello_spu_simd
mkdir -p "$OUT"
out=$(cd "$OUT" && pwd)
export PS3DK
PATH="$PS3DEV/bin:$PS3DEV/ppu/bin:$PS3DEV/spu/bin:$PATH"
s=$(cd "$SAMPLES/hello-spu-simd" && pwd)
spu_inc=$(cd "$INC_SPU" && pwd)
spu_lib=$(cd "$PS3DK/spu/lib" && pwd)
spu_sdk_inc=$(cd "$PS3DK/spu/include" && pwd)

# The SPU linker copies its output argument into .note.spu_name. A compiler
# prefix map does not cover this note, so pass a basename from inside OUT.
(cd "$out" && spu-g++ -O2 -std=c++17 -Dsys_spu_thread_exit=spu_thread_exit \
    -ffile-prefix-map="$s"=. -ffile-prefix-map="$out"=. \
    -I"$spu_inc" -I"$spu_sdk_inc" -o "$name.spu.elf" \
    "$s/spu/source/main.cpp" -L"$spu_lib" -lsputhread -lsimdmath -lm)
cp "$out/$name.spu.elf" "$out/${name}_bin"
(cd "$out" && bin2s -a 64 "${name}_bin" | ppu-as -o spu.o)
cat > "$out/${name}_bin.h" <<H
#include <ppu-types.h>
extern const u8 ${name}_bin[];
extern const u8 ${name}_bin_end[];
extern const u32 ${name}_bin_size;
H

cflags="-O2 -mcpu=cell -mhard-float -ffunction-sections -fdata-sections"
ppu-gcc $cflags -ffile-prefix-map="$s"=. -ffile-prefix-map="$out"=. \
    -I"$PS3DK/ppu/include" -I"$out" -Dmain=sample_main -Dprintf=rl_printf \
    -include stdio.h -c "$s/source/main.c" -o "$out/sample.o"
ppu-gcc $cflags -ffile-prefix-map="$here"=. -I"$PS3DK/ppu/include" -DOUT_PATH=\"/dev_hdd0/tmp/$name.txt\" \
    -c "$here/rl_out.c" -o "$out/rl_out.o"
ppu-gcc -mcpu=cell -B"$PS3DK/ppu/lib/" -B"$PS3DEV/ppu/powerpc64-ps3-elf/lib/" -L"$PS3DK/ppu/lib" \
    "$out/sample.o" "$out/rl_out.o" "$out/spu.o" -lrt -llv2 -lm -o "$out/$name.elf"

ppu-strip "$out/$name.elf" -o "$out/$name.stripped.elf"
sprxlinker "$out/$name.stripped.elf"
[ "${ELF_ONLY:-0}" != 1 ] || exit 0
make_self "$out/$name.stripped.elf" "$out/$name.self"

appid=RLFT00003
contentid=UP0001-${appid}_00-0000000000000000
rm -rf "$out/pkg"
mkdir -p "$out/pkg/USRDIR"
cp "$PS3DEV/bin/ICON0.PNG" "$out/pkg/ICON0.PNG"
make_self_npdrm "$out/$name.stripped.elf" "$out/pkg/USRDIR/EBOOT.BIN" "$contentid" >/dev/null
sfo --title "relift PPU+SPU simd" --appid "$appid" -f "$PS3DEV/bin/sfo.xml" "$out/pkg/PARAM.SFO"
pkg --contentid "$contentid" "$out/pkg/" "$out/$name.pkg" >/dev/null
cp "$out/$name.pkg" "$out/$name.gnpdrm.pkg"
package_finalize "$out/$name.gnpdrm.pkg"
sha256sum "$out/$name.elf" "$out/$name.stripped.elf" "$out/$name.self" "$out/$name.pkg" "$out/$name.gnpdrm.pkg"
