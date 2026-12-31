#!/bin/sh
set -eu
cd "$(dirname "$0")/../../../.."
work=$(mktemp -d "${TMPDIR:-/tmp}/relift-nds-flush.XXXXXX")
trap 'rm -rf -- "$work"' EXIT HUP INT TERM
"${CC:-clang}" -D_GNU_SOURCE -Wall -Wextra -Werror -Wno-attributes \
    -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -Iruntime/core -Iruntime/core/include -Iruntime/cpus/arm32 -Iruntime/cpus/arm32/include \
    -Iruntime/cpus/teak/include -Iruntime/guests/nds -Iruntime/guests/nds/run -Iruntime/guests/nds/run/include \
    runtime/host/wasm/tests/nds-save-flush.c runtime/guests/nds/save.c runtime/core/filesave.c \
    runtime/guests/nds/run/play.c runtime/guests/nds/run/ports_gen.c runtime/core/ports.c \
    -o "$work/test"
"$work/test" "$work"
