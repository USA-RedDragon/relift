#!/bin/sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
cache=${1:-$HOME/.cache/relift/mame-oracle}
shift || true
cc=${CC:-clang}
work=$cache/ep-run
mkdir -p "$work/scripts" "$work/out"
rt=$root/runtime
$cc -std=c11 -O1 -I"$rt/guests/enterprise" -I"$rt/chips/floppy" -I"$rt/chips/wd" -I"$rt/core/include" -I"$rt/core" \
    "$here/ep/relift-step.c" "$rt"/guests/enterprise/*.c "$rt"/chips/wd/*.c "$rt"/chips/floppy/*.c -o "$cache/bin/relift-step"
names=$(python3 "$here/ep-scripts.py" "$work/scripts" "$@")
for n in $names; do
    "$cache/bin/ep-step" < "$work/scripts/$n.txt" > "$work/out/$n.mame"
    "$cache/bin/relift-step" < "$work/scripts/$n.txt" > "$work/out/$n.relift"
    printf '%s ' "$n"
    python3 "$here/ep-compare.py" "$work/out/$n.mame" "$work/out/$n.relift"
done
