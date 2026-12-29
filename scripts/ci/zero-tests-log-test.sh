#!/usr/bin/env bash
# The cargo guard checks harnesses, not a subprocess's nested test output.
. "$(dirname "$0")/lib.sh"
. "$ROOT/scripts/ci/shell-test-receipts.sh"
relift_receipt_plan zero-tests-log-test nonempty_nested empty_headers later_empty
work=$(mktemp -d "$CI_WORK/zero-tests-log.XXXXXX")
trap 'rm -rf "$work"' EXIT
printf '%s\n' \
  '     Running unittests src/lib.rs (target/debug/deps/example)' \
  'running 388 tests' \
  "coreutils: unknown program 'prog'" \
  'running 0 tests' \
  'test result: ok. 0 passed; 0 failed; 388 filtered out' \
  'test example ... ok' \
  'test result: ok. 388 passed; 0 failed' > "$work/nested"
ci_no_zero_tests "$work/nested" || {
  echo 'zero-tests-log-test: rejected a nested process inside a nonempty harness' >&2
  exit 1
}
relift_receipt_report nonempty_nested pass
for header in \
  '     Running tests/empty.rs (target/debug/deps/empty)' \
  '   Doc-tests empty' \
  $'     \033[1;32mRunning\033[0m tests/empty.rs (C:\\target\\empty.exe)\r' \
  ''; do
  printf '%s\n' "$header" 'running 0 tests' > "$work/empty"
  if ci_no_zero_tests "$work/empty" > "$work/log" 2>&1; then
    echo 'zero-tests-log-test: accepted an empty harness' >&2
    exit 1
  fi
  grep -q 'ci: a test binary ran 0 tests:' "$work/log" || {
    echo 'zero-tests-log-test: failure was not the zero-test diagnostic' >&2
    exit 1
  }
done
relift_receipt_report empty_headers pass
printf '%s\n' \
  '     Running tests/empty.rs (target/debug/deps/empty)' \
  'running 0 tests' >> "$work/nested"
if ci_no_zero_tests "$work/nested" > "$work/log" 2>&1; then
  echo 'zero-tests-log-test: accepted a later empty harness' >&2
  exit 1
fi
grep -q 'ci: a test binary ran 0 tests:' "$work/log" || {
  echo 'zero-tests-log-test: later failure was not the zero-test diagnostic' >&2
  exit 1
}
relift_receipt_report later_empty pass
echo 'zero-tests-log-test: ok'
