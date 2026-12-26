#!/bin/sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
cache=${1:-$HOME/.cache/relift/mame-oracle}
bin=$cache/mame-a8572262e93dbc7125d34ba01ce05440044c5beb/wdoracle
work=$cache/wd
mkdir -p "$work/roms" "$work/cfg" "$work/nvram" "$work/out"
[ -f "$work/fm.mfi" ] || python3 -I "$here/gen_disk.py" "$work"
stub_roms() {
    [ -s "$work/$1.xml" ] || "$bin" -listxml "$1" > "$work/$1.xml"
    python3 -I -c '
import os, sys, xml.etree.ElementTree as et
root = et.parse(sys.argv[1]).getroot()
for m in root.findall("machine"):
    d = os.path.join(sys.argv[2], m.get("name"))
    os.makedirs(d, exist_ok=True)
    for r in m.findall("rom"):
        if r.get("status") == "nodump" or r.get("size") is None:
            continue
        with open(os.path.join(d, r.get("name")), "wb") as f:
            f.write(bytes([0xF3, 0x76]) * (int(r.get("size")) // 2))
' "$work/$1.xml" "$work/roms"
}
run() {
    set=$1 board=$2 disk=$3 script=$4 name=$5 fm=${6:-}
    stub_roms "$set"
    cp "$work/$disk" "$work/out/$name.mfi"
    env ${fm:+ORACLE_FM=1} ORACLE_SCRIPT="$here/$script" ORACLE_OUT="$work/out/$name.txt" ORACLE_BOARD="$board" \
        SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy \
        "$bin" "$set" -rompath "$work/roms" -flop1 "$work/out/$name.mfi" -autoboot_script "$here/oracle.lua" \
        -video none -sound none -nothrottle -skip_gameinfo -nomouse -cfg_directory "$work/cfg" \
        -nvram_directory "$work/nvram" -homepath "$work" -noreadconfig > "$work/out/$name.log" 2>&1 || true
    tail -1 "$work/out/$name.txt"
}
[ -z "${ONLY:-}" ] || [ "$ONLY" = "$(echo ampro ampro mfm.mfi script-mfm.txt wd1772 | cut -d" " -f5)" ] && run ampro ampro mfm.mfi script-mfm.txt wd1772
[ -z "${ONLY:-}" ] || [ "$ONLY" = "$(echo kaypro484 kaypro mfm.mfi script-mfm.txt fd1793 | cut -d" " -f5)" ] && run kaypro484 kaypro mfm.mfi script-mfm.txt fd1793
[ -z "${ONLY:-}" ] || [ "$ONLY" = "$(echo osborne1 osborne mfm.mfi script-mfm.txt mb8877 | cut -d" " -f5)" ] && run osborne1 osborne mfm.mfi script-mfm.txt mb8877
[ -z "${ONLY:-}" ] || [ "$ONLY" = "$(echo rm380z34e rm380z fm.mfi script-fm.txt fd1771 | cut -d" " -f5)" ] && run rm380z34e rm380z fm.mfi script-fm.txt fd1771
[ -z "${ONLY:-}" ] || [ "$ONLY" = "$(echo kaypro484 kaypro fm.mfi script-fm.txt fd1793-fm 1 | cut -d" " -f5)" ] && run kaypro484 kaypro fm.mfi script-fm.txt fd1793-fm 1
[ -z "${ONLY:-}" ] || [ "$ONLY" = "$(echo osborne1 osborne fm.mfi script-fm.txt mb8877-fm 1 | cut -d" " -f5)" ] && run osborne1 osborne fm.mfi script-fm.txt mb8877-fm 1
echo "$work/out"
