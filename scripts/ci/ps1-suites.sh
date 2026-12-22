#!/usr/bin/env bash
. "$(dirname "$0")/lib.sh"

url=https://github.com/JaCzekanski/ps1-tests/releases/download/build-158/tests.zip
sha256=5de0e82854c1a511697a7ade381c2d778ec4b2fff4a7d7ac79e8098c35eb859b
part=${1:-1/1}
[ "$#" -le 1 ] || { echo 'usage: ps1-suites.sh [I/N]' >&2; exit 2; }
work=$(mktemp -d "$CI_WORK/ps1-suites.XXXXXX")
trap 'rm -rf "$work"' EXIT
fetch "$url" "$sha256" "$CI_WORK/ps1-tests-$sha256.zip"
unzip -q "$CI_WORK/ps1-tests-$sha256.zip" -d "$work/rel"
only=$(python3 -I check/ps1-tests/compare.py "$work/rel" --part "$part" --list)
skip=gte_test-all_test-all,mdec_movie_movie-15bit,mdec_movie_movie-24bit,spu_toolbox_toolbox,gpu_benchmark_benchmark
RELIFT_PS1_SUITE_ONLY=$only RELIFT_PS1_SUITE_DIR=$work/rel RELIFT_PS1_SUITE_OUT=$work/lift RELIFT_PS1_SUITE_SKIP=$skip \
  cargo test --locked -j "${CI_JOBS:-2}" -p relift-ps1 --test lift ps1_tests_suite_lifts -- --exact --nocapture
FRAMES=600 WALL=60 JOBS=${CI_JOBS:-2} sh check/ps1-tests/run.sh "$work"
python3 -I check/ps1-tests/compare.py "$work/rel" "$work/out" check/ps1-tests/expected.tsv --part "$part"
