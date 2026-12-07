#!/bin/bash
# decaf-run.sh RPX OUTLOG [ms]: run an RPX in decaf-emu's CLI (no window, no JIT: the interpreter), log to OUTLOG.
set -u
D=${RELIFT_WIIU_EXT:-$(cd "$(dirname "$0")" && pwd)}/decaf-emu
RPX=$(realpath "$1"); OUT=$(realpath -m "$2"); MS=${3:-8000}
export HOME=$D/home XDG_CONFIG_HOME=$D/home/config XDG_DATA_HOME=$D/home/data XDG_CACHE_HOME=$D/home/cache
mkdir -p "$D/home/config" "$D/home/data" "$D/home/cache" "$D/sd"
timeout $((MS / 1000 + 60)) "$D/build/obj/decaf-cli" play --log-stdout --log-level=debug --no-jit \
    --resources-path="$D/src/resources" --sdcard-path="$D/sd" --mlc-path="$D/home/mlc" --slc-path="$D/home/slc" \
    --timeout_ms="$MS" "$RPX" >"$OUT" 2>&1
echo "decaf rc $?" >&2
