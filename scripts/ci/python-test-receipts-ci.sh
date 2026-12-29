set -euo pipefail
root=$(mktemp -d "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/python-test-receipts.XXXXXX")
trap 'rm -rf -- "$root"' EXIT
run_rc=0
RELIFT_TEST_RECEIPTS_DIR=$root python3 -B scripts/ci/python-test-receipts.py "$@" || run_rc=$?
receipt_rc=0
python3 -B scripts/ci/test-receipts.py "$root" || receipt_rc=$?
printf 'Python receipt verdict: command=%s receipt=%s\n' "$run_rc" "$receipt_rc"
if (( run_rc )); then exit "$run_rc"; fi
exit "$receipt_rc"
