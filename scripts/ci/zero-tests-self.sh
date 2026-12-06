#!/usr/bin/env bash
# Self-test of the rule that a test step that runs 0 tests fails (lib.sh's
# cargo wrapper and ci_no_zero_tests): a deliberately empty filter must turn
# the step red, and a filter that matches must stay green. Without this a
# renamed test or a stale filter would pass as an empty success.
. "$(dirname "$0")/lib.sh"

crate=relift-ir
if (cargo test --locked -p "$crate" --lib -- zero_tests_self_test_matches_nothing) >/dev/null 2>&1; then
  echo "zero-tests-self: cargo test with a filter that matches nothing passed; it must fail" >&2
  exit 1
fi
echo "zero-tests-self: the empty filter failed, as it must"
cargo test --locked -p "$crate" --lib
