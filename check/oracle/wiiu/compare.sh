#!/bin/sh
# compare.sh NAME LOGDIR [oracles]: the OSReport text of NAME in the Cemu and decaf-emu logs of LOGDIR
# (NAME.cemu.txt, NAME.decaf.txt, from run.sh) must be equal; with `oracles` = cemu or decaf only that
# one is required (a program the other emulator cannot run). Prints the text on success and exits 1 on a
# difference. The text is what tests/fixture/expected/NAME.txt holds.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
name=$1; dir=$2; which=${3:-both}
c=$(mktemp); d=$(mktemp)
trap 'rm -f "$c" "$d"' EXIT
python3 -I "$here/extract.py" cemu "$dir/$name.cemu.txt" > "$c"
[ "$which" = cemu ] || python3 -I "$here/extract.py" decaf "$dir/$name.decaf.txt" > "$d"
case $which in
cemu) cat "$c" ;;
decaf) cat "$d" ;;
*) diff -u "$c" "$d" >&2 || { echo "compare: Cemu and decaf-emu differ on $name" >&2; exit 1; }; cat "$c" ;;
esac
