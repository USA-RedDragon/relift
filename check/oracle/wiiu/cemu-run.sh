#!/bin/bash
# RELIFT_WIIU_EXT = the lane folder holding cemu/ and decaf-emu/. cemu-run.sh RPX OUTLOG [seconds]: run an RPX in Cemu under a private Xvfb, copy its log.txt to OUTLOG.
set -u
if [ -n "${TMPDIR:-}" ] && [ -z "${RELIFT_TEST_TMP_MOUNT:-}" ]; then
    root=$(cd "$(dirname "$0")/../../.." && pwd)
    exec sh "$root/runtime/tools/test-tmp-mount.sh" rw bash "$0" "$@"
fi
E=${RELIFT_WIIU_EXT:-$(cd "$(dirname "$0")" && pwd)}/cemu
RPX=$(realpath "$1"); OUT=$(realpath -m "$2"); T=${3:-25}
D=$((100 + RANDOM % 400))
export HOME=$E/home XDG_DATA_HOME=$E/home/data XDG_CONFIG_HOME=$E/home/config XDG_CACHE_HOME=$E/home/cache
rm -f "$E/home/data/Cemu/log.txt"
Xvfb :$D -screen 0 1280x720x24 >/dev/null 2>&1 & XP=$!
sleep 2
DISPLAY=:$D "$E/squashfs-root/AppRun" -g "$RPX" ${CEMU_ARGS:-} >"$E/cemu.out" 2>&1 & CP=$!
sleep "$T"
[ -n "${SHOT:-}" ] && DISPLAY=:$D import -window root "$SHOT" 2>/dev/null
kill $CP 2>/dev/null; sleep 2; kill -9 $CP 2>/dev/null
kill $XP 2>/dev/null
cp "$E/home/data/Cemu/log.txt" "$OUT" 2>/dev/null || echo "no log.txt" >&2
