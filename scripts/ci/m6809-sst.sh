#!/usr/bin/env bash
. "$(dirname "$0")/lib.sh"

data="$CI_WORK/m6809-oracle-cases"
if [ ! -d "$data" ] || [ -z "$(ls -A "$data" 2>/dev/null)" ]; then
  mkdir -p "$data"
  check/oracle/m6809/build.sh "$CI_WORK/m6809-oracle-src" "$CI_WORK/m6809-oracle-build"
  python3 -I check/oracle/m6809/gen.py --step "$CI_WORK/m6809-oracle-build/bin/m6809-step" --out "$data" -n 1000
fi

RELIFT_SST_M6809="$data" cargo test --release --locked -p relift-cpu-m6809 --test sst -- --nocapture
