#!/bin/sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
: "${PS3DEV:?}" "${OUT:?}"
PS3DEV=$(cd "$PS3DEV" && pwd)
PSL1GHT=${PSL1GHT:-$PS3DEV}
name=spu_sync
mkdir -p "$OUT"
out=$(cd "$OUT" && pwd)
PATH="$PS3DEV/bin:$PS3DEV/ppu/bin:$PS3DEV/spu/bin:$PATH"

(cd "$out" && spu-gcc -O2 -ffile-prefix-map="$here"=. -ffile-prefix-map="$out"=. \
    -I"$PSL1GHT/spu/include" -o "$name.spu.elf" "$here/spu.c" -L"$PSL1GHT/spu/lib" -lsputhread)
cp "$out/$name.spu.elf" "$out/${name}_bin"
(cd "$out" && bin2s -a 64 "${name}_bin" | ppu-as -o spu.o)
cat > "$out/${name}_bin.h" <<H
extern const u8 ${name}_bin[];
extern const u8 ${name}_bin_end[];
extern const u32 ${name}_bin_size;
H

cflags="-O2 -mcpu=cell -mhard-float -ffunction-sections -fdata-sections"
ppu-gcc $cflags -ffile-prefix-map="$here"=. -ffile-prefix-map="$out"=. \
    -I"$PSL1GHT/ppu/include" -I"$out" -Dmain=sample_main -Dprintf=rl_printf \
    -include stdio.h -c "$here/main.c" -o "$out/sample.o"
ppu-gcc $cflags -ffile-prefix-map="$here"=. -I"$PSL1GHT/ppu/include" -c "$here/heap.c" -o "$out/heap.o"
ppu-gcc $cflags -ffile-prefix-map="$here/.."=. -I"$PSL1GHT/ppu/include" -DOUT_PATH=\"/dev_hdd0/tmp/$name.txt\" \
    -c "$here/../rl_out.c" -o "$out/rl_out.o"
ppu-gcc -mcpu=cell -B"$PSL1GHT/ppu/lib/" -B"$PS3DEV/ppu/powerpc64-ps3-elf/lib/" -L"$PSL1GHT/ppu/lib" \
    "$out/sample.o" "$out/heap.o" "$out/rl_out.o" "$out/spu.o" -lrt -llv2 -lm -o "$out/$name.elf"

ppu-strip "$out/$name.elf" -o "$out/$name.stripped.elf"
sprxlinker "$out/$name.stripped.elf"
[ "${ELF_ONLY:-0}" != 1 ] || exit 0
make_self "$out/$name.stripped.elf" "$out/$name.self"
sha256sum "$out/$name.elf" "$out/$name.stripped.elf" "$out/$name.self"