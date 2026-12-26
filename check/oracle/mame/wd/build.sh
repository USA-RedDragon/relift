#!/bin/sh
set -eu
cache=${1:-$HOME/.cache/relift/mame-oracle}
commit=a8572262e93dbc7125d34ba01ce05440044c5beb
sum=eab663064172214cd8bcbb33064de32f359bdf3de85390d8fc487cf8e66f6c1d
src=$cache/mame-$commit
mkdir -p "$cache"
if [ ! -f "$src/makefile" ]; then
    curl -sfL -o "$src.tar.gz" "https://github.com/mamedev/mame/archive/$commit.tar.gz"
    echo "$sum  $src.tar.gz" | sha256sum -c -
    tar -xzf "$src.tar.gz" -C "$cache"
    rm "$src.tar.gz"
fi
(cd "$src" && make -j"${JOBS:-4}" \
    SOURCES=src/mame/ampro/ampro.cpp,src/mame/rm/rm380z.cpp,src/mame/kaypro/kaypro.cpp,src/mame/osborne/osborne1.cpp \
    SUBTARGET=wdoracle REGENIE=1 NOWERROR=1 OSD=sdl NO_USE_PORTAUDIO=1 NO_USE_PIPEWIRE=1 USE_QTDEBUG=0 TOOLS=0 \
    SYMBOLS=0 OPTIMIZE=2 > "$cache/wd-build.log" 2>&1) || { tail -40 "$cache/wd-build.log"; exit 1; }
echo "$src/wdoracle"
