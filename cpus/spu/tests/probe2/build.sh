#!/bin/sh
# Builds the second FP probe as a runnable SELF and an installable pkg
# (debug and gnpdrm), as the first probe's ppu/build.sh does.
#   PS3DEV=<lane ps3dev> PS3DK=<PSL1GHT install> OUT=<dir> build.sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
: "${PS3DEV:?}" "${PS3DK:?}" "${OUT:?}"
out=$OUT
export PS3DK
mkdir -p "$out"
PATH="$PS3DEV/bin:$PS3DEV/ppu/bin:$PATH"

python3 -I "$here/gen_conv.py" > "$out/conv_cases.h"
"$PS3DEV/spu/bin/spu-gcc" -O2 -g0 -ffreestanding -nostdlib -fno-builtin -Wall -Wextra \
    -I"$out" -Wl,-Ttext=0 -Wl,-e,_start \
    -o "$out/fp_probe2.elf" "$here/start.s" "$here/fp_probe2.c"
"$PS3DEV/spu/bin/spu-objcopy" -R .note.spu_name "$out/fp_probe2.elf"
cp "$out/fp_probe2.elf" "$out/spu.bin"
(cd "$out" && bin2s -a 64 spu.bin | ppu-as -o spu.bin.o)
{
    echo "extern const u8 spu_bin_end[];"
    echo "extern const u8 spu_bin[];"
    echo "extern const u32 spu_bin_size;"
} > "$out/spu_bin.h"

cflags="-O2 -Wall -Wextra -mcpu=cell -mhard-float -ffunction-sections -fdata-sections"
ppu-gcc $cflags -I"$PS3DK/ppu/include" -I"$out" -c "$here/ppu/main.c" -o "$out/main.o"
ppu-gcc -mcpu=cell -B"$PS3DK/ppu/lib/" -B"$PS3DEV/ppu/powerpc64-ps3-elf/lib/" -L"$PS3DK/ppu/lib" \
    "$out/main.o" "$out/spu.bin.o" -lsysutil -lrt -llv2 -o "$out/spu_fp_probe2.elf"

ppu-strip "$out/spu_fp_probe2.elf" -o "$out/spu_fp_probe2.stripped.elf"
sprxlinker "$out/spu_fp_probe2.stripped.elf"
make_self "$out/spu_fp_probe2.stripped.elf" "$out/spu_fp_probe2.self"

appid=RLFT00002
contentid=UP0001-${appid}_00-0000000000000000
rm -rf "$out/pkg"
mkdir -p "$out/pkg/USRDIR"
cp "$PS3DEV/bin/ICON0.PNG" "$out/pkg/ICON0.PNG"
make_self_npdrm "$out/spu_fp_probe2.stripped.elf" "$out/pkg/USRDIR/EBOOT.BIN" "$contentid" >/dev/null
sfo --title "relift SPU FP probe 2" --appid "$appid" -f "$PS3DEV/bin/sfo.xml" "$out/pkg/PARAM.SFO"
pkg --contentid "$contentid" "$out/pkg/" "$out/spu_fp_probe2.pkg" >/dev/null
cp "$out/spu_fp_probe2.pkg" "$out/spu_fp_probe2.gnpdrm.pkg"
package_finalize "$out/spu_fp_probe2.gnpdrm.pkg"
sha256sum "$out/fp_probe2.elf" "$out/spu_fp_probe2.stripped.elf" "$out/spu_fp_probe2.self" \
    "$out/spu_fp_probe2.pkg" "$out/spu_fp_probe2.gnpdrm.pkg"
