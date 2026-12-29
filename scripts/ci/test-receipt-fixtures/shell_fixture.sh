set -eu
. scripts/ci/shell-test-receipts.sh
relift_receipt_plan shell_fixture completed_case optional_case required_case

printf 'unrelated telemetry: lookup skipped\n'
relift_receipt_report completed_case pass

if [ "${FIXTURE_EXIT:-}" = 1 ]; then
    exit 0
fi

if [ "${FIXTURE_OMIT:-}" = 1 ]; then
    reason='optional shell prerequisite unavailable'
    [ "${FIXTURE_EMPTY_REASON:-}" != 1 ] || reason=
    relift_receipt_report optional_case skip "$reason"
else
    relift_receipt_report optional_case pass
fi

if [ "${FIXTURE_FAIL:-}" = 1 ]; then
    relift_receipt_report required_case fail
    exit 1
fi
relift_receipt_report required_case pass
