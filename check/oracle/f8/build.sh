#!/bin/sh
set -eu
commit=6065dea60b64442a9a64076c61c2093893e6d400
url=https://raw.githubusercontent.com/mamedev/mame/$commit/src/devices/cpu/f8/f8.cpp
sha256=d07e7ba25935e196376793a8e6cf8eb07130a800ec1a8974c2650c1af5fd1145
here=$(cd "$(dirname "$0")" && pwd)
cache=${1:-$HOME/.cache/relift/f8-oracle}
cxx=${CXX:-clang++}
mkdir -p "$cache/src" "$cache/bin"
src=$cache/src/f8.cpp
if ! echo "$sha256  $src" | sha256sum -c - >/dev/null 2>&1; then
    curl -fsSL -o "$src.part" "$url"
    echo "$sha256  $src.part" | sha256sum -c - >&2
    mv "$src.part" "$src"
fi
awk '
/^inline void f8_cpu_device::CLR_OZCS/ { on = 1 }
/^void f8_cpu_device::execute_run/ { on = 2 }
on { print }
on == 2 && /^}/ { on = 0 }
' "$src" > "$cache/src/f8-body.inc"
"$cxx" -std=c++17 -O1 -w -I"$cache/src" "$here/f8-step.cpp" -o "$cache/bin/f8-step"
echo "$cache/bin/f8-step"
