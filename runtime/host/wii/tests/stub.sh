#!/usr/bin/env bash
# Run a generated cartridge with deterministic VI/AI/controller stand-ins.
set -euo pipefail
host=$(cd "$(dirname "$0")/.." && pwd)
rt=$(cd "$host/../.." && pwd)
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
cd "$1"
sms=$rt/guests/sms
z80=$rt/cpus/z80
core=$rt/core
flags=(-std=gnu11 -O2 -D_GNU_SOURCE -DRL_CARTRIDGE -DRL_NO_DEBUG_STUB -DRL_NO_NATIVE_EXEC
       -Werror -ffunction-sections -fdata-sections -I"$core" -I"$core/include" -I"$sms" -I"$sms/run"
       -I"$sms/run/include" -I"$z80" -I"$z80/include" -I"$host/tests/stub")
cc "${flags[@]}" -Dmain=rl_cartridge_main -c c/program.c -o "$work/program.o"
cc "${flags[@]}" "$work/program.o" c/rom.c c/*/*.c "$sms"/*.c "$sms"/run/*.c "$z80/z80.c" \
    "$core"/{desc,dispatch,crash,thread,filesave}.c "$core/cartridge/services.c" "$host"/{audio,input,video}.c \
    "$host/tests/stub/frame.c" -Wl,--gc-sections -lm -o "$work/frame"
"$work/frame" "$work/save.bin"
