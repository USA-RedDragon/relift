#!/usr/bin/env bash
# Import, build and run the cases of runtime/guests/gb/devtests/ci_cases.toml.
# Then scripts/ci/gdb-gb.sh, gdb-gba.sh, gdb-nds.sh and gdb-n64.sh stop a Game Boy, a Game Boy Advance, a DS and an N64 program with gdb, with the same relift.
# With PART/PARTS (such as 2/3), only the ROMs ci_corpus.py deals to that
# part; with gdb, only the gdb steps; with neither, all of it.
# Usage: gb-corpus.sh [PART/PARTS | gdb]
. "$(dirname "$0")/lib.sh"

part=${1:-all}
target=${CARGO_TARGET_DIR:-target}
cargo build --locked -p relift
if [ "$part" != gdb ]; then
  only=()
  case "$part" in
    behavior-*) only=(--cases runtime/guests/gb/devtests/ci_behavior_cases.toml --part "${part#behavior-}");;
    all) ;;
    *) only=(--part "$part");;
  esac
  python3 -I runtime/guests/gb/devtests/ci_corpus.py --relift "$target/debug/relift" \
    --roms "$CI_WORK/gb-roms" --fetch --work "$CI_WORK/gb-work" --jobs "${CI_JOBS:-4}" "${only[@]}"
fi
if [ "$part" = gdb ] || [ "$part" = all ]; then
  scripts/ci/gdb-gb.sh "$target/debug/relift"
  scripts/ci/gdb-gba.sh "$target/debug/relift"
  scripts/ci/gdb-nds.sh "$target/debug/relift"
  scripts/ci/gdb-n64.sh "$target/debug/relift"
  scripts/ci/gdb-linux.sh "$target/debug/relift"
fi
