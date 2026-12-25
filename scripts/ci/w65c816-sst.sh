#!/usr/bin/env bash
. "$(dirname "$0")/lib.sh"

sst_commit=307c63f5673c8c6b861c52f71ddb89212a227480
data="$CI_WORK/65816-sst-$sst_commit/v1"
mkdir -p "$data"

while read -r sum name; do
  fetch "https://raw.githubusercontent.com/SingleStepTests/65816/$sst_commit/v1/$name" "$sum" "$data/$name"
done < "$ROOT/scripts/ci/w65c816-sst.sha256"

RELIFT_SST_65816="$data" cargo test --release --locked -p relift-cpu-w65c816 --test sst -- --nocapture
