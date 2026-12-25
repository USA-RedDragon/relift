#!/bin/sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
cache=${1:-$HOME/.cache/relift/simcoupe-oracle}
shift || true
cc=${CC:-clang}
rt=$root/runtime
work=$cache/run
mkdir -p "$work/progs" "$work/out" "$cache/home/.simcoupe"
printf 'firstrun=0\nvisiblearea=3\nfastreset=0\n' > "$cache/home/.simcoupe/SimCoupe.cfg"
$cc -std=c11 -O1 -I"$rt/guests/samcoupe" -I"$rt/chips/saa1099" -I"$rt/chips/floppy" -I"$rt/chips/wd" \
    -I"$rt/core/include" -I"$rt/core" "$here/relift-replay.c" "$rt"/guests/samcoupe/*.c "$rt"/chips/saa1099/*.c \
    "$rt"/chips/wd/*.c "$rt"/chips/floppy/*.c -o "$cache/bin/relift-replay"
python3 -I -c 'import sys; b = bytearray(b"\xff" * 32768); b[0:3] = b"\xf3\x18\xfe"; open(sys.argv[1], "wb").write(b)' \
    "$work/stub.rom"
names=$(python3 "$here/sam-progs.py" "$work/progs" "$@")
for n in $names; do
    if [ ! -s "$work/out/$n.trace" ] || [ "$work/progs/$n.bin" -nt "$work/out/$n.trace" ]; then
        HOME=$cache/home SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy RELIFT_PROG=$work/progs/$n.bin \
            RELIFT_TRACE=$work/out/$n.trace RELIFT_FRAMEDUMP=$work/out/$n.frames RELIFT_FRAMES=${RELIFT_FRAMES:-48} \
            timeout 120 "$cache/bin/simcoupe" -rom "$work/stub.rom" > "$work/out/$n.log" 2>&1 || true
    fi
    echo "== $n"
    "$cache/bin/relift-replay" "$work/out/$n.trace" "$work/out/$n.frames" 93568 16
done
