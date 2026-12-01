#!/bin/sh
# Builds the runtime's arm64 tests with a larger case count for the FP flag
# bound tests (test_fp_flags_bounds.c) and runs them: a soak of the inline FP
# fast paths against the exact layer, run once when they change.
# usage: scripts/fp-flags-soak.sh [cases per test, default 50000000]
set -eu
n=${1:-50000000}
cd "$(dirname "$0")/../runtime"
make -j"$(nproc)" BUILD=build/soak OPT="-O2 -DBOUNDS_N=$n" build/soak/arm64_tests
exec build/soak/arm64_tests fp_flags_bounds
