#!/bin/sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
cache=${1:-$HOME/.cache/relift/mame-oracle}
commit=ccc8b7dcbe95d5ee34cf2a45fa625e6edc1601eb
sum=7bf2e44d1401ef698973c682b7f908999632b6b9762f8f9ead89d4a0c17871bf
src=$cache/mame-$commit
work=$cache/upd765
mkdir -p "$cache" "$work/roms/specpls3" "$work/cfg" "$work/nvram" "$work/out"
if [ ! -d "$src" ]; then
    curl -sfL -o "$src.tar.gz" "https://github.com/mamedev/mame/archive/$commit.tar.gz"
    echo "$sum  $src.tar.gz" | sha256sum -c -
    tar -xzf "$src.tar.gz" -C "$cache"
    rm "$src.tar.gz"
fi
(cd "$src" && make -j"${JOBS:-4}" SOURCES=src/mame/sinclair/specpls3.cpp SUBTARGET=pls3oracle REGENIE=1 NOWERROR=1 \
    OSD=sdl NO_USE_PORTAUDIO=1 NO_USE_PIPEWIRE=1 USE_QTDEBUG=0 TOOLS=0 SYMBOLS=0 OPTIMIZE=2 > "$work/build.log" 2>&1)
fuse=https://sourceforge.net/p/fuse-emulator/fuse/ci/master/tree/roms
for i in 0 1 2 3; do
    curl -sfL -o "$work/plus3-$i.rom" "$fuse/plus3-$i.rom?format=raw"
done
cat "$work/plus3-0.rom" "$work/plus3-1.rom" > "$work/roms/specpls3/40092.ic7"
cat "$work/plus3-2.rom" "$work/plus3-3.rom" > "$work/roms/specpls3/40093.ic8"
python3 -I -c '
import sys, zlib
want = {"40092.ic7": 0x9bc85686, "40093.ic8": 0xdb551783}
for path in sys.argv[1:]:
    name = path.rsplit("/", 1)[1]
    if zlib.crc32(open(path, "rb").read()) != want[name]:
        sys.exit(name + ": CRC differs from MAME specpls3")
' "$work/roms/specpls3/40092.ic7" "$work/roms/specpls3/40093.ic8"
python3 -I "$here/gen_edsk.py" "$work/disk.dsk"
cp "$work/disk.dsk" "$work/disk-wp.dsk"
chmod 444 "$work/disk-wp.dsk"
run() {
    ORACLE_SCENARIO="$here/$1" ORACLE_OUT="$work/out/$2" SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy \
        "$src/pls3oracle" specpls3 -rompath "$work/roms" -flop1 "$work/$3" -autoboot_script "$here/oracle.lua" \
        -video none -sound none -nothrottle -skip_gameinfo -nomouse -cfg_directory "$work/cfg" \
        -nvram_directory "$work/nvram" -homepath "$work" -noreadconfig > "$work/out/$2.log" 2>&1
}
run scenario.txt main.txt disk.dsk
run scenario-wp.txt wp.txt disk-wp.dsk
python3 -I "$here/gen_test.py" "$here/scenario.txt" "$work/out/main.txt" "$here/scenario-wp.txt" "$work/out/wp.txt" \
    "$work/out/upd765_mame_steps.h"
echo "$work/out/upd765_mame_steps.h"
