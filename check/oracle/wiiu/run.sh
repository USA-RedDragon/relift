#!/bin/sh
# run.sh EXT NAME.rpx OUTDIR: runs an RPX headless in both emulators installed under EXT (see README.md),
# writing OUTDIR/NAME.cemu.txt and OUTDIR/NAME.decaf.txt. The emulators' OS logs are the oracle.
set -eu
ext=$1; rpx=$2; out=$3
n=$(basename "$rpx" .rpx)
mkdir -p "$out"
RELIFT_WIIU_EXT="$ext" "$(dirname "$0")/cemu-run.sh" "$rpx" "$out/$n.cemu.txt" "${CEMU_SECONDS:-12}"
RELIFT_WIIU_EXT="$ext" "$(dirname "$0")/decaf-run.sh" "$rpx" "$out/$n.decaf.txt" "${DECAF_MS:-6000}" || true
