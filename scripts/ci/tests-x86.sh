#!/usr/bin/env bash
# The x86 lifter's tests: the crates of cpus/x86 (their known answers run the
# lifted forms of every vector), relift-linux (the i386 Linux guest, which
# builds on them) and relift's emit_x86* and emit_x64 tests (the emitted C
# against the native CPU's answers). Apart from the other test jobs,
# which they would take past their 15 minutes.
. "$(dirname "$0")/lib.sh"

cargo test --locked -p relift-cpu-x86 -p relift-cpu-x86-rt -p relift-cpu-x86-gen -p relift-linux
if [ "${1:-all}" != crates ]; then
  cargo test --locked -p relift --test 'emit_x86*' --test emit_x64
fi
