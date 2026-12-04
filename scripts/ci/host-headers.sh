#!/usr/bin/env bash
# Fetch the pinned SDL3 and opus release tarballs (the versions and sha256 of
# runtime/tools/cross/android_deps.py) and lay out their headers as
# OUT/SDL3/*.h and OUT/opus/*.h, for `make -C runtime host-check` on a host
# without the packages. Headers only: host-check compiles with -fsyntax-only.
# Usage: host-headers.sh OUT
. "$(dirname "$0")/lib.sh"

out=${1:?usage: host-headers.sh OUT}
deps=runtime/tools/cross/android_deps.py
pin() { sed -n "s/^$1 = \"\\(.*\\)\"\$/\\1/p" "$deps"; }
sdl_ver=$(pin SDL_VERSION)
opus_ver=$(pin OPUS_VERSION)
[ -n "$sdl_ver" ] && [ -n "$opus_ver" ] || { echo "host-headers.sh: no pins in $deps" >&2; exit 1; }

sdl_tgz="$CI_WORK/SDL3-$sdl_ver.tar.gz"
opus_tgz="$CI_WORK/opus-$opus_ver.tar.gz"
fetch "https://github.com/libsdl-org/SDL/releases/download/release-$sdl_ver/SDL3-$sdl_ver.tar.gz" "$(pin SDL_SHA256)" "$sdl_tgz"
fetch "https://downloads.xiph.org/releases/opus/opus-$opus_ver.tar.gz" "$(pin OPUS_SHA256)" "$opus_tgz"

rm -rf "$out"
mkdir -p "$out/opus"
tar -xzf "$sdl_tgz" -C "$out" --strip-components=2 "SDL3-$sdl_ver/include/SDL3"
tar -xzf "$opus_tgz" -C "$out/opus" --strip-components=2 "opus-$opus_ver/include"
[ -f "$out/SDL3/SDL.h" ] && [ -f "$out/opus/opus.h" ] || { echo "host-headers.sh: headers missing in $out" >&2; exit 1; }
echo "host-headers: SDL3 $sdl_ver and opus $opus_ver in $out"
