#!/usr/bin/env bash
# The relift crate's tests that tests-relift-e2e.sh does not run: its library,
# binaries, doc tests and every test target not named e2e*, so a new target
# lands in exactly one of the two. The tests run under macOS's default limit
# of 256 open files on every host, so a test that holds more at once fails
# here too, not only on a Mac.
. "$(dirname "$0")/lib.sh"

args=(--lib --bins)
while read -r name; do
  # e2e*: tests-relift-e2e.sh; emit_x86*, emit_x64: tests-x86.sh.
  case $name in e2e* | emit_x86* | emit_x64) ;; *) args+=(--test "$name") ;; esac
done < <(cargo metadata --no-deps --format-version 1 --locked |
  jq -r '.packages[] | select(.name == "relift") | .targets[] | select(.kind | index("test")) | .name')
cargo test -p relift --locked --no-run "${args[@]}"
(ulimit -n 256 && cargo test -p relift --locked "${args[@]}")
cargo test -p relift --locked --doc
