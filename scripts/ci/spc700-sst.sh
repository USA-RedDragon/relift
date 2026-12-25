#!/usr/bin/env bash
. "$(dirname "$0")/lib.sh"

sst_commit=67d15f492b2740964abd4efd1229e0ec9c342228
data="$CI_WORK/spc700-sst-$sst_commit/v1"
mkdir -p "$data"

while read -r sum name; do
  fetch "https://raw.githubusercontent.com/SingleStepTests/spc700/$sst_commit/v1/$name" "$sum" "$data/$name"
done < "$ROOT/scripts/ci/spc700-sst.sha256"

RELIFT_SST_SPC700="$data" cargo test --release --locked -p relift-cpu-spc700 --test sst -- --nocapture
