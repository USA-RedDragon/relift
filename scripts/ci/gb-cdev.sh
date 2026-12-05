#!/usr/bin/env bash
# Build the rustyboi oracle and compare relift's Game Boy device path
# against it on the ROMs of runtime/guests/gb/devtests/ci_cases.toml
# (runtime/guests/gb/devtests/devcmp_corpus.py), then the self-check that a
# one-M-cycle error is caught.
. "$(dirname "$0")/lib.sh"

oracle=$(check/oracle/rustyboi/build.sh "$CI_WORK/gb-oracle" | tail -n 1)
make -C runtime -j"${CI_JOBS:-2}" CC=clang GBORACLE_LIB="$oracle" build/host/gb_devcmp
devcmp=runtime/build/host/gb_devcmp
python3 -I runtime/guests/gb/devtests/devcmp_corpus.py --devcmp "$devcmp" --fetch \
  --roms "$CI_WORK/gb-roms" --work "$CI_WORK/gb-devcmp" --jobs "${CI_JOBS:-4}"
if "$devcmp" --skew 4 --frames 2 "$CI_WORK/gb-roms/blargg/cpu_instrs/cpu_instrs.gb"; then
  echo "error: gb_devcmp missed a skew of one M-cycle" >&2
  exit 1
fi
