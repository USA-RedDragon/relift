#!/bin/sh
# C compiler for the wasm32-wasip1 build of Rust crates with C sources: zig cc with the WASI libc.
# The cc crate passes --target=wasm32-wasip1; zig names it wasm32-wasi.
args=
for a in "$@"; do
  case "$a" in
    --target=*) ;;
    *) args="$args '$a'" ;;
  esac
done
eval exec zig cc -target wasm32-wasi "$args"
