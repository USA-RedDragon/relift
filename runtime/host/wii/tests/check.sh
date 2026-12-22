#!/usr/bin/env bash
# Run from an empty scratch directory with an absolute path to this tree's relift.
set -euo pipefail
tests=$(cd "$(dirname "$0")" && pwd)
rt=$(cd "$tests/../../.." && pwd)
root=$PWD
cli=$(realpath "$1")
mkdir cache linux out
for name in tone color; do
    python3 "$tests/fixture.py" "$name"
    mkdir "$name" "linux/$name"
    (
        cd "$name"
        "$cli" --cache-dir "$root/cache" import "$root/$name.sms"
        RELIFT_SMS_TRACE="$root/$name.tsv" "$cli" --cache-dir "$root/cache" --runtime-dir "$rt" \
            --package.appimage never -j 1 build
    )
    build="$root/cache/projects/$name/build/host"
    if [ "${RL_WII_LONG_TEST:-0}" = 1 ]; then
        "$tests/../build-sms.sh" "$build" "out/$name" -DRL_WII_TEST
        RELIFT_VIDEO=headless RELIFT_AUDIO=null ${RUNNER:-} "$build/$name" --headless --frames 30 --stats \
            --png-dir "linux/$name" --dump-ram "linux/$name/ram" --wav "linux/$name/pcm.wav"
        ${RUNNER:-} "$tests/dolphin.sh" "out/$name.dol" "dolphin-$name"
        python3 "$tests/compare.py" "linux/$name" "dolphin-$name"
    else
        "$tests/stub.sh" "$build"
        "$tests/../build-sms.sh" "$build" "out/$name" -DRL_WII_TEST '-DRL_WII_TEST_FRAMES="1"'
        RELIFT_VIDEO=headless RELIFT_AUDIO=null ${RUNNER:-} "$build/$name" --headless --frames 1 --stats --no-save \
            >"linux/$name/result.log" 2>&1
        ${RUNNER:-} "$tests/dolphin.sh" "out/$name.dol" "dolphin-$name"
        python3 "$tests/one.py" "linux/$name/result.log" "dolphin-$name/Logs/dolphin.log"
    fi
done
