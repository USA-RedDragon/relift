#!/bin/sh
# Builds the SPU floating-point probe as a runnable PS3 program:
# fp_probe.elf (SPU, ../build.sh) embedded in the PPU loader main.c, linked
# against PSL1GHT and packaged as spu_fp_probe.self (make_self) and
# spu_fp_probe.fake.self (fself).
#
#   PS3DEV=<toolchain> PS3DK=<PSL1GHT install> OUT=<dir> ppu/build.sh
#
# PS3DEV must hold ppu/, spu/ and bin/ (make_self, sprxlinker, fself,
# bin2s); PS3DK the PSL1GHT headers, libraries and lv2 startfiles.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
: "${PS3DEV:?set PS3DEV}"
: "${PS3DK:?set PS3DK (the PSL1GHT install root)}"
out=${OUT:?set OUT to a build directory}
export PS3DK
mkdir -p "$out"
PATH="$PS3DEV/bin:$PS3DEV/ppu/bin:$PATH"

# The SPU program, embedded as spu_bin (PSL1GHT's bin2o).
OUT="$out" PS3DEV="$PS3DEV" "$here/../build.sh"
cp "$out/fp_probe.elf" "$out/spu.bin"
(cd "$out" && bin2s -a 64 spu.bin | ppu-as -o spu.bin.o)
{
    echo "extern const u8 spu_bin_end[];"
    echo "extern const u8 spu_bin[];"
    echo "extern const u32 spu_bin_size;"
} > "$out/spu_bin.h"

# The PPU loader. -B finds the lv2 startfiles: PS3DK's (lv2-crt0.o,
# lv2.ld) and PSL1GHT's lv2-crtn.o in PS3DEV's own startfile directory.
cflags="-O2 -Wall -Wextra -mcpu=cell -mhard-float -ffunction-sections -fdata-sections"
ppu-gcc $cflags -I"$PS3DK/ppu/include" -I"$out" -c "$here/main.c" -o "$out/main.o"
ppu-gcc -mcpu=cell -B"$PS3DK/ppu/lib/" -B"$PS3DEV/ppu/powerpc64-ps3-elf/lib/" -L"$PS3DK/ppu/lib" \
    "$out/main.o" "$out/spu.bin.o" -lsysutil -lrt -llv2 -o "$out/spu_fp_probe.elf"

# SELF: strip, sprxlinker, make_self (and the fself variant for loaders
# that want it), as PSL1GHT's ppu_rules do.
ppu-strip "$out/spu_fp_probe.elf" -o "$out/spu_fp_probe.stripped.elf"
sprxlinker "$out/spu_fp_probe.stripped.elf"
make_self "$out/spu_fp_probe.stripped.elf" "$out/spu_fp_probe.self"
fself "$out/spu_fp_probe.stripped.elf" "$out/spu_fp_probe.fake.self"

# Installable package, as PSL1GHT's ppu_rules build one: an NPDRM EBOOT.BIN,
# PARAM.SFO and ICON0.PNG, as a debug pkg and a finalized (gnpdrm) pkg for
# retail-mode CFW.
appid=RLFT00001
contentid=UP0001-${appid}_00-0000000000000000
rm -rf "$out/pkg"
mkdir -p "$out/pkg/USRDIR"
cp "$PS3DEV/bin/ICON0.PNG" "$out/pkg/ICON0.PNG"
make_self_npdrm "$out/spu_fp_probe.stripped.elf" "$out/pkg/USRDIR/EBOOT.BIN" "$contentid" >/dev/null
sfo --title "relift SPU FP probe" --appid "$appid" -f "$PS3DEV/bin/sfo.xml" "$out/pkg/PARAM.SFO"
pkg --contentid "$contentid" "$out/pkg/" "$out/spu_fp_probe.pkg" >/dev/null
cp "$out/spu_fp_probe.pkg" "$out/spu_fp_probe.gnpdrm.pkg"
package_finalize "$out/spu_fp_probe.gnpdrm.pkg"
sha256sum "$out/spu_fp_probe.self" "$out/spu_fp_probe.fake.self" "$out/spu_fp_probe.pkg" "$out/spu_fp_probe.gnpdrm.pkg"
