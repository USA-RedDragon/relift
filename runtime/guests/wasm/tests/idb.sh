#!/bin/sh
set -eu
cd "$(dirname "$0")/../../.."
d=${WASM_DEPS_DIR:?set WASM_DEPS_DIR to a private absolute directory built by deps.sh}
w=guests/wasm
${CC:-cc} -std=gnu11 -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -I"$w" -Icore/include core/finish.c -Ithird_party/tests/sqlite \
    "$w/tests/test_idb.c" "$w/idb.c" "$w/loop.c" "$w/value.c" "$d/sqlite3.o" \
    -lm -lpthread -ldl -o "$d/test_idb"
file=$(mktemp "$d/store.XXXXXX")
trap 'rm -f "$file" "$file-journal" "$file-wal" "$file-shm"' EXIT
"$d/test_idb" "$file"
