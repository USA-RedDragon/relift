#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../../../.."
d=$(mktemp -d)
trap 'rm -rf -- "$d"' EXIT
cargo run --locked --offline -p relift-3ds --example dsp_probe -- "$d"
objects=()
for source in "$d"/uploads.c "$d"/ctr_dsp_image_*/*.c; do
    object="$source.o"
    "${CC:-clang}" -std=c11 -O1 -Iruntime/core/include -Iruntime/cpus/teak/include \
        -Iruntime/guests/3ds -c "$source" -o "$object"
    objects+=("$object")
done
make -C runtime -j4 BUILD="$d/build" OPT=-O1 CFLAGS="-DCTR_DSP_PROBE -I$d" \
    --eval="$d/build/3ds_tests: ${objects[*]}" test-3ds
