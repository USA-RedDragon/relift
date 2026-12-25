#!/bin/sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
: "${PS3DEV:?}" "${PS3DK:?}" "${OUT:?}"
PS3DEV=$(cd "$PS3DEV" && pwd)
PS3DK=$(cd "$PS3DK" && pwd)
name=rsx_tex
mkdir -p "$OUT"
out=$(cd "$OUT" && pwd)
PSL1GHT=$PS3DK
export PS3DK PSL1GHT
PATH="$PS3DEV/bin:$PS3DEV/ppu/bin:$PATH"

objs=""
for s in quad.vcg tex.fcg proj.fcg; do
    base=${s%.*}
    case $s in
    *.vcg) ext=vpo profile=rsx_vp ;;
    *) ext=fpo profile=rsx_fp ;;
    esac
    rsx-cgc -quiet -profile $profile -bin -o "$out/$base.$ext" "$here/$s"
    (cd "$out" && bin2s -a 64 "$base.$ext" | ppu-as -o "$base.$ext.o")
    sym="${base}_$ext"
    printf 'extern const u8 %s_end[];\nextern const u8 %s[];\nextern const u32 %s_size;\n' "$sym" "$sym" "$sym" >"$out/${sym}.h"
    objs="$objs $out/$base.$ext.o"
done

cflags="-O2 -mcpu=cell -mhard-float -ffunction-sections -fdata-sections"
ppu-gcc $cflags -ffile-prefix-map="$here"=. -I"$out" -I"$PS3DK/ppu/include" -include ppu-types.h -c "$here/$name.c" -o "$out/$name.o"
ppu-gcc -mcpu=cell -B"$PS3DK/ppu/lib/" -B"$PS3DEV/ppu/powerpc64-ps3-elf/lib/" -L"$PS3DK/ppu/lib" \
    "$out/$name.o" $objs -lrsx -lgcm_sys -lsysutil -lrt -llv2 -lm -o "$out/$name.full.elf"
ppu-strip "$out/$name.full.elf" -o "$out/$name.elf"
sprxlinker "$out/$name.elf"
[ "${ELF_ONLY:-0}" != 1 ] || { sha256sum "$out/$name.elf"; exit 0; }
make_self "$out/$name.elf" "$out/$name.self"
sha256sum "$out/$name.elf" "$out/$name.self"
