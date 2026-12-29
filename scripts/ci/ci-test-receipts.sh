set -euo pipefail

scratch=$(mktemp -d "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/relift-receipts.XXXXXX")
trap 'rm -rf -- "$scratch"' EXIT
export TMPDIR=$scratch CI_WORK=$scratch/work RELIFT_CI=1
unset RELIFT_TEST_RECEIPTS_DIR

run_checked() {
  local label=$1 optional=$2 dir run_rc=0 receipt_rc=0
  shift 2
  dir=$(mktemp -d "$scratch/$label.XXXXXX") || return 1
  RELIFT_TEST_RECEIPTS_DIR=$dir "$@" || run_rc=$?
  local -a args=()
  if [[ -n $optional ]]; then args+=(--optional "$optional"); fi
  python3 -B scripts/ci/test-receipts.py "$dir" "${args[@]}" || receipt_rc=$?
  printf 'RECEIPT_VERDICT %s command=%s receipt=%s\n' "$label" "$run_rc" "$receipt_rc"
  if (( run_rc )); then return "$run_rc"; fi
  return "$receipt_rc"
}

negative=$scratch/negative.log
fixture=scripts/ci/test-receipt-fixtures/shell_fixture.sh
rc=0
run_checked incomplete '' env FIXTURE_EXIT=1 bash "$fixture" >"$negative" 2>&1 || rc=$?
test "$rc" = 1
grep -qF 'optional_case: planned, no result' "$negative"
grep -qFx 'RECEIPT_VERDICT incomplete command=0 receipt=1' "$negative"
rc=0
run_checked nonzero '' bash -c 'bash "$1"; exit 42' bash "$fixture" >"$negative" 2>&1 || rc=$?
test "$rc" = 42
grep -qFx 'RECEIPT_VERDICT nonzero command=42 receipt=0' "$negative"
printf 'Receipt gate negative controls passed\n'

cargo test --locked -p relift-proc --lib --no-run --message-format=json >"$scratch/proc.json"
proc_test=$(python3 - "$scratch/proc.json" <<'PY'
import json
import sys

with open(sys.argv[1], encoding='utf-8') as stream:
    path, = (event['executable'] for line in stream
             if (event := json.loads(line)).get('executable')
             and event['target']['name'] == 'relift_proc')
print(path)
PY
)
run_checked rust '' python3 -B scripts/ci/rust-test-receipts.py "$proc_test"
run_checked python '' python3 -B scripts/ci/python-test-receipts.py scripts/ci/test_test_receipts.py
run_checked shell '' bash scripts/ci/zero-tests-log-test.sh

cc=${CC:-clang}
make -C runtime -j"${RELIFT_RECEIPT_BUILD_JOBS:-4}" CC="$cc" BUILD="$scratch/core" "$scratch/core/core_tests" >"$scratch/cc.log" 2>&1 || {
  cat "$scratch/cc.log" >&2
  exit 1
}
core_test() (
  cd runtime || exit
  export RELIFT_VIDEO=headless
  "$scratch/core/core_tests"
)
run_checked c scripts/ci/receipt-optional-linux-core.tsv core_test >"$scratch/core.log" 2>&1 || {
  cat "$scratch/core.log" >&2
  exit 1
}
grep -E '^(not run: |test receipts: |RECEIPT_VERDICT )' "$scratch/core.log"
