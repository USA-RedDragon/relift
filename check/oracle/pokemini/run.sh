#!/bin/sh
set -eu
if [ $# -ne 2 ]; then
    echo "usage: check/oracle/pokemini/run.sh BUILD WORK" >&2
    exit 2
fi
here=$(cd "$(dirname "$0")" && pwd)
build=$1
work=$2
mkdir -p "$work"
python3 -I "$here/gen.py" "$work"
while read -r name clocks flags; do
    if [ "$flags" = video ] || [ "$flags" = sound ] || [ "$flags" = port ]; then
        "$build/pokemini-trace" "$work/$name.min" "$clocks" "$work/$name.bin" "$flags"
    else
        "$build/pokemini-trace" "$work/$name.min" "$clocks" "$work/$name.bin"
    fi
    echo "== $name $(sha256sum < "$work/$name.min" | cut -c1-16) $(sha256sum < "$work/$name.bin" | cut -c1-64)"
    modes="exact oracle-rates oracle"
    [ "$flags" = video ] && modes="$modes oracle-lcd=0x7e oracle-lcd=0x7d oracle-lcd=0x7b oracle-lcd=0x77 oracle-lcd=0x6f oracle-lcd=0x5f oracle-lcd=0x3f"
    [ "$flags" = sound ] && modes="$modes oracle-audio=0x6 oracle-audio=0x5 oracle-audio=0x3 oracle-audio=0x0"
    [ "$flags" = port ] && modes="$modes oracle-eeprom=0x1e oracle-eeprom=0x1d oracle-eeprom=0x1b oracle-eeprom=0x17 oracle-eeprom=0x0f oracle-eeprom=0x00"
    for rates in $modes; do
        echo "-- $rates"
        if [ "$flags" = video ]; then
            "$build/pokemini-compare" "$work/$name.bin" "$rates" "${LISTED:-5}" "$work/$name.min"
        else
            "$build/pokemini-compare" "$work/$name.bin" "$rates" "${LISTED:-5}"
        fi
    done
done < "$work/programs.txt"
