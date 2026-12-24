#!/bin/sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=$(mktemp -d "${TMPDIR:-$HOME/.cache}/fiberbin.XXXXXX")
llvm-mc -triple=aarch64 -filetype=obj -o "$out/fiber.o" "$here/fiber.s"
llvm-objcopy -O binary --only-section=.text "$out/fiber.o" "$here/fiber.bin"
rm -rf "$out"
