#!/bin/sh
set -eu
commit=6065dea60b64442a9a64076c61c2093893e6d400
url=https://raw.githubusercontent.com/mamedev/mame/$commit/src/devices/cpu/mcs48/mcs48.cpp
sha256=383a09ec56fc7cd3e1a828d95ef1d68680a0db5fba70b355ad881f41273c53ff
here=$(cd "$(dirname "$0")" && pwd)
cache=${1:-$HOME/.cache/relift/mcs48-oracle}
cxx=${CXX:-clang++}
mkdir -p "$cache/src" "$cache/bin"
src=$cache/src/mcs48.cpp
if ! echo "$sha256  $src" | sha256sum -c - >/dev/null 2>&1; then
    curl -fsSL -o "$src.part" "$url"
    echo "$sha256  $src.part" | sha256sum -c -
    mv "$src.part" "$src"
fi
awk '
/^u8 mcs48_cpu_device::opcode_fetch/ { on = 1 }
/^    OPCODE TABLES/ { on = 0 }
/^#define OP\(_a\)/ { on = 1 }
/s_upi41_opcodes\[256\] =/ { on = 0 }
/^void mcs48_cpu_device::check_irqs/ { on = 1 }
/^void mcs48_cpu_device::execute_run/ { on = 0 }
on { print }
' "$src" | grep -v '^/\*\*\*\|^\*\*\*\|^    INITIALIZATION\|^    EXECUTION\|^    OPCODE HANDLERS\|^#define OPHANDLER' > "$cache/src/mcs48-body.inc"
sed -n 's/^OPHANDLER( *\([a-z0-9_]*\) *).*/    void \1();/p' "$src" > "$cache/src/mcs48-handlers.inc"
"$cxx" -std=c++17 -O1 -w -I"$cache/src" "$here/mcs48-step.cpp" -o "$cache/bin/mcs48-step"
echo "$cache/bin/mcs48-step"
