#!/bin/sh
set -eu
cd "$(dirname "$0")/../../../.."
work=$(mktemp -d "${TMPDIR:-/tmp}/relift-port-input.XXXXXX")
trap 'rm -rf -- "$work"' EXIT HUP INT TERM
"${CC:-clang}" -D_GNU_SOURCE -Wall -Wextra -Werror -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -Iruntime/core -Iruntime/core/include -Iruntime/third_party/emu2149 -Iruntime/chips/via6522 -Iruntime/cpus/m6809 -Iruntime/cpus/m6809/include \
    -Iruntime/guests/vectrex -Iruntime/guests/vectrex/run -Iruntime/guests/vectrex/run/include \
    runtime/host/wasm/tests/port-input.c runtime/core/ports.c runtime/guests/supervision/ports.c \
    runtime/guests/gb/ports_gen.c runtime/guests/gba/ports_gen.c runtime/guests/n64/ports_gen.c \
    runtime/guests/sms/ports_gen.c runtime/guests/nds/run/ports_gen.c runtime/guests/genesis/run/ports_gen.c \
    -o "$work/test"
"$work/test"
