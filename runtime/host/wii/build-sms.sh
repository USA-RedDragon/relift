#!/usr/bin/env bash
# Link a relift-generated SMS build tree into a static Wii application.
set -euo pipefail
if (( $# < 2 )); then
    echo "usage: $0 <build/host> <output-base> [extra compiler flags...]" >&2
    exit 2
fi
host=$(cd "$(dirname "$0")" && pwd)
rt=$(cd "$host/../.." && pwd)
output=$(realpath -m "$2")
mkdir -p "$(dirname "$output")"
cd "$1"
shift 2
sdk=${DEVKITPRO:-/opt/devkitpro}
cc=${DEVKITPPC:-$sdk/devkitPPC}/bin/powerpc-eabi-gcc
ogc=$sdk/libogc
sms=$rt/guests/sms
z80=$rt/cpus/z80
core=$rt/core
flags=(-std=gnu11 -DGEKKO -DHW_RVL -mrvl -mcpu=750 -meabi -mhard-float -O3
       -ffunction-sections -fdata-sections -DRL_CARTRIDGE -DRL_NO_DEBUG_STUB
       -I"$ogc/include" -I"$core/include" -I"$core" -I"$sms" -I"$sms/run"
       -I"$sms/run/include" -I"$z80" -I"$z80/include" "$@")
"$cc" "${flags[@]}" -Dmain=rl_cartridge_main -c c/program.c -o "$output.program.o"
"$cc" "${flags[@]}" -Wl,--gc-sections -Wl,-Map,"$output.map" -o "$output.elf" \
    "$output.program.o" c/rom.c c/*/*.c "$sms"/*.c "$sms"/run/*.c "$z80/z80.c" \
    "$core"/{desc,dispatch,crash,thread,filesave}.c "$core/cartridge/services.c" "$host"/*.c \
    -L"$ogc/lib/wii" -lwiiuse -lbte -lfat -logc -lm
"$sdk/tools/bin/elf2dol" "$output.elf" "$output.dol"
