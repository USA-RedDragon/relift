#!/bin/sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
cache=${1:-$HOME/.cache/relift/saa1099-oracle}
shift || true
scale=${RELIFT_SAA_SCALE:-0.0909090909}
work=$cache/run
mkdir -p "$work/scripts" "$work/out"
names=$(python3 "$here/saa-scripts.py" "$work/scripts" "$@")
printf '%-20s %-62s %-62s %s\n' script "relift vs SAASound" "relift vs MAME" "SAASound vs MAME"
for n in $names; do
    "$cache/bin/saasound-step" < "$work/scripts/$n.txt" > "$work/out/$n.saasound"
    "$cache/bin/mame-saa-step" < "$work/scripts/$n.txt" > "$work/out/$n.mame"
    "$cache/bin/relift-saa-step" < "$work/scripts/$n.txt" > "$work/out/$n.relift"
    a=$(python3 "$here/saa-compare.py" "relift:$work/out/$n.relift" "saasound:$work/out/$n.saasound" "$scale")
    b=$(python3 "$here/saa-compare.py" "relift:$work/out/$n.relift" "mame:$work/out/$n.mame" "$scale")
    c=$(python3 "$here/saa-compare.py" "saasound:$work/out/$n.saasound" "mame:$work/out/$n.mame")
    printf '%-20s %-62s %-62s %s\n' "$n" "$a" "$b" "$c"
done
