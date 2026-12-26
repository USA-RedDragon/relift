#!/bin/sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
cache=${1:-$HOME/.cache/relift/mame-oracle}
bin=$cache/mame-a8572262e93dbc7125d34ba01ce05440044c5beb/trs80oracle
work=$cache/trs80
mkdir -p "$work/cfg" "$work/nvram" "$work/out"
for set in trs80 trs80l2 trs80m3 trs80m4; do
    [ -s "$work/$set.xml" ] || "$bin" -listxml "$set" > "$work/$set.xml"
done
run() {
    script=$1
    name=$(basename "$script" .txt)
    name=${name#script-}
    head=$(head -1 "$script")
    set=$(echo "$head" | awk '{print $3}')
    variant=$(echo "$head" | awk '{print $5}')
    extra=$(echo "$head" | cut -d' ' -f7-)
    roms=$work/roms-$variant
    mkdir -p "$roms"
    for s in trs80 trs80l2 trs80m3 trs80m4; do
        python3 -I "$here/stubs.py" "$work/$s.xml" "$roms" "$work/out" "$variant"
    done
    cass=
    kind=$(sed -n 2p "$script" | awk '$2 == "cas" {print $3}')
    if [ -n "$kind" ]; then
        python3 -I "$here/gen_cas.py" "$kind" "$work/out/$name.cas"
        cass="-cass $work/out/$name.cas"
    fi
    env ORACLE_SCRIPT="$script" ORACLE_OUT="$work/out/$name.txt" SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy \
        "$bin" "$set" $extra $cass -rompath "$roms" -autoboot_script "$here/oracle.lua" \
        -video none -sound none -nothrottle -skip_gameinfo -nomouse -cfg_directory "$work/cfg" \
        -nvram_directory "$work/nvram" -homepath "$work" -noreadconfig > "$work/out/$name.log" 2>&1 || true
    tail -1 "$work/out/$name.txt" || true
}
for s in "$here"/script-*.txt; do
    case "${ONLY:-}" in "" | *"$(basename "$s" .txt | sed 's/^script-//')"*) run "$s" ;; esac
done
echo "$work/out"
