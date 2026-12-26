#!/bin/sh
set -eu
if [ $# -ne 2 ]; then
    echo "usage: check/oracle/pokemini/build.sh POKEMINI_SRC OUT" >&2
    exit 2
fi
src=$(cd "$1" && pwd)
here=$(cd "$(dirname "$0")" && pwd)
out=$2
(cd "$src" && sha256sum -c --quiet "$here/sources.txt")
mkdir -p "$out/obj"
cc=${CC:-zig cc}
com=$src/libretro/libretro-common
flags="-std=gnu99 -O2 -w -D__LIBRETRO__ -DNO_RTC -I$src/libretro -I$com/include -I$src/source -I$src/freebios -I$src/resource"
objs=""
for f in $(awk '$2 ~ /\.c$/ && $2 !~ /Hardware\.c$/ {print $2}' "$here/sources.txt"); do
    o=$out/obj/$(echo "$f" | tr / _).o
    $cc $flags -c "$src/$f" -o "$o"
    objs="$objs $o"
done
$cc $flags -DMinxCPU_OnRead=pm_hw_read -DMinxCPU_OnWrite=pm_hw_write -DMinxCPU_OnIRQAct=pm_hw_irq_act \
    -DMinxPRC_On72HzRefresh=pm_hw_refresh \
    -c "$src/source/Hardware.c" -o "$out/obj/Hardware.o"
$cc $flags -c "$here/harness.c" -o "$out/obj/harness.o"
$cc $objs "$out/obj/Hardware.o" "$out/obj/harness.o" -lm -o "$out/pokemini-trace"
rt=$here/../../../runtime
$cc -std=c11 -O2 -Wall -Wextra -Werror -I"$rt/guests/pokemini" -I"$rt/core/include" -I"$rt/cpus/s1c88/include" \
    "$here/compare.c" "$rt/guests/pokemini/pokemini.c" "$rt/guests/pokemini/irq.c" \
    "$rt/guests/pokemini/timers.c" "$rt/guests/pokemini/prc.c" "$rt/guests/pokemini/lcd.c" "$rt/guests/pokemini/audio.c" \
    "$rt/guests/pokemini/input.c" "$rt/guests/pokemini/port.c" "$rt/guests/pokemini/eeprom.c" -lm -o "$out/pokemini-compare"
echo "$out/pokemini-trace"
