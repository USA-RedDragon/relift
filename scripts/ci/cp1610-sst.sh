#!/usr/bin/env bash
. "$(dirname "$0")/lib.sh"

out="$CI_WORK/cp1610-oracle"
bin=$("$ROOT/check/oracle/cp1610/build.sh" "$out" | tail -n 1)
data="$out/cp1610.jsonl"
"$bin" 40 > "$data"
echo "$(cat "$ROOT/scripts/ci/cp1610-sst.sha256")  $data" | sha256sum -c -

RELIFT_SST_CP1610="$data" cargo test --release --locked -p relift-cpu-cp1610 --test sst -- --nocapture
