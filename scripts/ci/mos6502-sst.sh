#!/usr/bin/env bash
. "$(dirname "$0")/lib.sh"

sst_commit=2f6980a2d95757486c7bee24355c360e40e2a224
base="$CI_WORK/65x02-sst-$sst_commit"
data="$base/6502/v1"
cmos="$base/65c02"
nes="$base/nes6502/v1"
mkdir -p "$data" "$cmos" "$nes"

while read -r sum name; do
  fetch "https://raw.githubusercontent.com/SingleStepTests/65x02/$sst_commit/6502/v1/$name" "$sum" "$data/$name"
done < "$ROOT/scripts/ci/mos6502-sst.sha256"

while read -r sum name; do
  fetch "https://raw.githubusercontent.com/SingleStepTests/65x02/$sst_commit/${name%%/*}/v1/${name#*/}" "$sum" "$cmos/$name"
done < "$ROOT/scripts/ci/mos6502-sst-65c02.sha256"

while read -r sum name; do
  fetch "https://raw.githubusercontent.com/SingleStepTests/65x02/$sst_commit/nes6502/v1/$name" "$sum" "$nes/$name"
done < "$ROOT/scripts/ci/mos6502-sst-nes6502.sha256"

RELIFT_SST_6502="$data" RELIFT_SST_65C02="$cmos" RELIFT_SST_NES6502="$nes" cargo test --release --locked -p relift-cpu-mos6502 --test sst -- --nocapture
