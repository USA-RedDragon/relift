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
while read -r name clocks; do
    "$build/pokemini-trace" "$work/$name.min" "$clocks" "$work/$name.bin"
    echo "== $name $(sha256sum < "$work/$name.min" | cut -c1-16) $(sha256sum < "$work/$name.bin" | cut -c1-64)"
    for rates in exact oracle-rates oracle; do
        echo "-- $rates"
        "$build/pokemini-compare" "$work/$name.bin" "$rates" "${LISTED:-5}"
    done
done < "$work/programs.txt"
