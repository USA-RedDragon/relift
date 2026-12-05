#!/bin/sh
# SPDX-License-Identifier: MIT
set -eu
here=$(cd "$(dirname "$0")" && pwd)
cache=${1:-$HOME/.cache/relift/ps1-oracle}
version=1.32.1
sha256=de7eb94ab66212ae7758376524368a8ab208234b33796625ca630547dbc83832
tarball=$cache/mednafen-$version.tar.xz
mkdir -p "$cache"
if [ ! -f "$tarball" ]; then
    curl -fsSL -o "$tarball.part" "https://mednafen.github.io/releases/files/mednafen-$version.tar.xz"
    mv "$tarball.part" "$tarball"
fi
echo "$sha256  $tarball" | sha256sum -c -
rm -rf "$cache/src" "$cache/build"
mkdir -p "$cache/src" "$cache/build"
tar xf "$tarball" -C "$cache/src"
for p in "$here"/patches/*.patch; do
    patch -d "$cache/src/mednafen" -p1 < "$p"
done
cd "$cache/build"
"$cache/src/mednafen/configure" --prefix="$cache" \
    --disable-apple2 --disable-gb --disable-gba --disable-lynx --disable-md --disable-nes --disable-ngp \
    --disable-pce --disable-pce-fast --disable-pcfx --disable-sasplay --disable-sms --disable-snes \
    --disable-snes-faust --disable-ss --disable-ssfplay --disable-vb --disable-wswan --disable-debugger \
    --disable-jack
make -j"$(nproc)"
make install
echo "$cache/bin/mednafen"
