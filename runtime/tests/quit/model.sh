#!/bin/sh
# Exhaustive Linux test; no runtime archive or window backend required.
set -eu
cd "$(dirname "$0")/../../core"
bin=$(mktemp "${TMPDIR:-.}/quit-model.XXXXXXXX")
trap 'rm -f "$bin"' EXIT
${CC:-clang} -std=c11 -D_GNU_SOURCE -DRL_STATIC_RUNTIME -DRL_BUILDING_RUNTIME -I. -Iinclude \
    -Wall -Wextra -Werror -O2 -ffunction-sections -Wl,--gc-sections ../tests/quit/model.c -pthread -lm -o "$bin"
"$bin"
