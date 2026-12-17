#!/bin/bash
# RELIFT_WIIU_EXT = the lane folder holding cemu/. cemu-frame.sh RPX|WUHB OUTDIR [seconds] [shots]:
# run in Cemu under a private Xvfb and, after `seconds`, press F12 `shots` times one second apart. Cemu's
# screenshot key saves the TV texture at its own size (1280x720 for a 720p TV buffer, 1920x1080 for 1080p),
# not the window, so the PNGs compare pixel for pixel with relift's RELIFT_WIIU_DUMP frames. Copies the
# PNGs, log.txt and a picture of the whole screen (root.png, for a look only) to OUTDIR.
set -u
if [ -n "${TMPDIR:-}" ] && [ -z "${RELIFT_TEST_TMP_MOUNT:-}" ]; then
    root=$(cd "$(dirname "$0")/../../.." && pwd)
    exec sh "$root/runtime/tools/test-tmp-mount.sh" rw bash "$0" "$@"
fi
E=${RELIFT_WIIU_EXT:-$(cd "$(dirname "$0")" && pwd)}/cemu
RPX=$(realpath "$1"); OUT=$(realpath -m "$2"); T=${3:-20}; N=${4:-1}
mkdir -p "$OUT"
export HOME=$E/home XDG_DATA_HOME=$E/home/data XDG_CONFIG_HOME=$E/home/config XDG_CACHE_HOME=$E/home/cache
S=$E/home/config/Cemu/settings.xml
# save_screenshot: F12 writes a file (screenshots/) instead of the clipboard.
grep -q save_screenshot "$S" || sed -i 's#</content>#  <save_screenshot>true</save_screenshot>\n</content>#' "$S"
rm -f "$E/home/data/Cemu/log.txt"
rm -rf "$E/home/data/Cemu/screenshots"
D=$((100 + RANDOM % 400))
Xvfb :$D -screen 0 1920x1200x24 >/dev/null 2>&1 & XP=$!
sleep 2
DISPLAY=:$D "$E/squashfs-root/AppRun" -g "$RPX" ${CEMU_ARGS:-} >"$OUT/cemu.out" 2>&1 & CP=$!
sleep "$T"
W=$(DISPLAY=:$D xdotool search --onlyvisible --pid $CP 2>/dev/null | head -1)
for _ in $(seq 1 "$N"); do
    DISPLAY=:$D xdotool windowfocus "$W" 2>/dev/null
    DISPLAY=:$D xdotool mousemove 960 600 key F12
    sleep 1
done
sleep 2
DISPLAY=:$D import -window root "$OUT/root.png" 2>/dev/null
kill $CP 2>/dev/null; sleep 2; kill -9 $CP 2>/dev/null
kill $XP 2>/dev/null
cp "$E/home/data/Cemu/log.txt" "$OUT/log.txt" 2>/dev/null || echo "no log.txt" >&2
n=0
for f in "$E/home/data/Cemu/screenshots"/Screenshot_*.png; do
    [ -f "$f" ] || continue
    n=$((n + 1))
    cp "$f" "$OUT/tv-cemu-$n.png"
done
echo "cemu-frame: $n frame(s) in $OUT" >&2
[ "$n" -gt 0 ]
