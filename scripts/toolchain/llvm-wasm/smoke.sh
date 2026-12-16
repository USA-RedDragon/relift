#!/usr/bin/env bash
# Compile, link and run a C program with the packed toolchain under Node's WASI.
# Usage: smoke.sh TOOLCHAIN_DIR WORKDIR
set -euo pipefail
tc=$(cd "$1" && pwd)
w=$(mkdir -p "$2" && cd "$2" && pwd)
here=$(cd "$(dirname "$0")" && pwd)
cat >"$w/hello.c" <<'C'
#include <stdio.h>
int main(void) { printf("relift %d\n", 6 * 7); return 0; }
C
run() { local mod=$1; shift; TC=$tc W=$w node --no-warnings "$here/run.mjs" "$mod" "$@"; }
run bin/clang.wasm --target=wasm32-wasip1 --sysroot=/tc/sysroot -resource-dir /tc/resource -O2 -c /w/hello.c -o /w/hello.o
run bin/wasm-ld.wasm -o /w/hello.wasm /tc/sysroot/lib/wasm32-wasip1/crt1-command.o /w/hello.o \
  -L/tc/sysroot/lib/wasm32-wasip1 -lc /tc/resource/lib/wasm32-unknown-wasip1/libclang_rt.builtins.a
node --no-warnings --input-type=module -e '
import { WASI } from "node:wasi";
import fs from "node:fs";
const wasi = new WASI({ version: "preview1", args: ["hello"], returnOnExit: true });
const m = await WebAssembly.compile(fs.readFileSync(process.argv[1]));
process.exit(wasi.start(await WebAssembly.instantiate(m, wasi.getImportObject())));
' "$w/hello.wasm" | tee "$w/hello.out"
[ "$(cat "$w/hello.out")" = "relift 42" ]
echo "smoke ok"
