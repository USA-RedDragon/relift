#!/bin/sh
# C compiler for the wasm32-wasip1 build of Rust crates with C sources: zig cc with the WASI libc.
# The cc crate passes --target=wasm32-wasip1; zig names it wasm32-wasi.
for a in "$@"; do
  shift
  case "$a" in
    --target=*) ;;
    *) set -- "$@" "$a" ;;
  esac
done
exec zig cc -target wasm32-wasi "$@" -mcpu=generic
