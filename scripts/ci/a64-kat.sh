#!/usr/bin/env bash
# The A64 known answers recorded from the Thor (cpus/arm64/tests/kat): every
# case on the IR interpreter and as emitted C compiled with clang. No
# hardware is needed; `relift-check kat record` makes the files.
. "$(dirname "$0")/lib.sh"

# Dev builds: the release build of relift (fat LTO over the x86 lifter)
# took most of the job, and the cases run in about a minute either way.
# PART interp or emit: the hosted job's two halves; none runs both.
case ${1:-all} in
  interp) cargo test --locked -p relift-cpu-arm64 --test kat ;;
  emit) cargo test --locked -p relift --test emit_a64_kat ;;
  all)
    cargo test --locked -p relift-cpu-arm64 --test kat
    cargo test --locked -p relift --test emit_a64_kat
    ;;
  *) echo "usage: a64-kat.sh [interp|emit]" >&2; exit 2 ;;
esac
