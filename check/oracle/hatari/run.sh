#!/bin/sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
cache=${1:-$HOME/.cache/relift/hatari-oracle}
version=2.6.1
sum=75f09c8deddb511b8c1574b84c507743097db9abc6edbb078f942efa8677547e
src=$cache/hatari-$version
work=$cache/run
mkdir -p "$cache" "$work/home"
if [ ! -x "$cache/build/src/hatari" ]; then
    curl -sfL -o "$cache/hatari.tgz" "https://github.com/hatari/hatari/archive/refs/tags/v$version.tar.gz"
    echo "$sum  $cache/hatari.tgz" | sha256sum -c -
    tar -xzf "$cache/hatari.tgz" -C "$cache"
    mkdir -p "$cache/build"
    (cd "$cache/build" && cmake "$src" -DCMAKE_BUILD_TYPE=Release > cmake.log && make -j"${JOBS:-8}" hatari > make.log)
fi
python3 -I "$here/gen_prg.py" "$work"
python3 -I "$here/../mame/wd/gen_disk.py" "$work" hatari
printf 'r sr=$2700\n' > "$work/sup.ini"
printf 'b pc=$1100 :once :quiet :file %s/sup.ini\n' "$work" > "$work/dbg.ini"
HOME=$work/home SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy "$cache/build/src/hatari" --log-level fatal \
    --fast-forward on --sound off --tos none --machine st --disk-a "$work/disk.st" --fastfdc off \
    --trace fdc --trace-file "$work/trace.txt" --parse "$work/dbg.ini" --run-vbls 3000 "$work/fdc.prg" \
    > "$work/hatari.out" 2>&1
python3 -I "$here/to_replay.py" "$work/trace.txt" > "$work/hatari.log" 2> "$work/index.txt"
echo "$work/hatari.log index $(cat "$work/index.txt")"
