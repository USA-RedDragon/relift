#!/bin/sh
set -eu
cd "$(dirname "$0")/../../.."
d=${WASM_DEPS_DIR:?set WASM_DEPS_DIR to a private absolute directory built by deps.sh}
m=$d/mbedtls/library
w=guests/wasm
${CC:-cc} -std=gnu11 -O1 -Wall -Wextra -Werror -I"$w" -Icore/include core/finish.c -Ithird_party/curl/include \
    "$w/tests/test_fetch.c" "$w/fetch.c" "$w/loop.c" "$w/value.c" \
    "$d/curl/lib/libcurl.a" "$m/libmbedtls.a" "$m/libmbedx509.a" "$m/libmbedcrypto.a" \
    -lm -lpthread -ldl -o "$d/test_fetch"
NO_PROXY=localhost,127.0.0.1 python3 "$w/tests/fetch.py" "$d" "$d/test_fetch"
