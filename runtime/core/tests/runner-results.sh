#!/bin/sh
set -eu
runner=$1
work=$(mktemp -d "${TMPDIR:-/tmp}/relift-runner-results.XXXXXX")
trap 'rm -rf -- "$work"' EXIT
unset RELIFT_TEST_ONE RELIFT_TEST_NOFORK RELIFT_TEST_RESULT_FILE RELIFT_TEST_RECEIPTS_DIR RELIFT_VK_REQUIRE RELIFT_TEST_KLOG RELIFT_TEST_XID

printf 'runner_xid_probe_passes_slowly\n' >"$work/want"
TMPDIR="$work/missing" "$runner" --list-cases runner_xid_probe_passes_slowly >"$work/inventory"
cmp "$work/want" "$work/inventory"
if "$runner" --list-cases relift_no_such_test_case >"$work/empty"; then
    exit 1
fi
[ ! -s "$work/empty" ]

"$runner" --list-cases runner_results_probe >"$work/inventory"
[ "$(wc -l <"$work/inventory")" -eq 3 ]
for mode in fork nofork; do
    if [ "$mode" = nofork ]; then
        export RELIFT_TEST_NOFORK=1
    fi
    rc=0
    RELIFT_TEST_RESULT_PROBE=1 RELIFT_TEST_RESULT_FILE="$work/$mode" \
        "$runner" runner_results_probe || rc=$?
    [ "$rc" -eq 1 ]
    cut -f1 "$work/$mode" >"$work/cases"
    cmp "$work/inventory" "$work/cases"
    awk -F '\t' 'NF != 2 || $1 != "runner_results_probe_" $2 { exit 1 }' "$work/$mode"
done
unset RELIFT_TEST_NOFORK

rc=0
RELIFT_TEST_RESULT_PROBE=1 RELIFT_TEST_RESULT_FILE="$work/error" \
    "$runner" runner_results_abnormal_child || rc=$?
[ "$rc" -eq 1 ]
printf 'runner_results_abnormal_child\terror\n' >"$work/want"
cmp "$work/want" "$work/error"

if RELIFT_TEST_RESULT_FILE="$work/absent" "$runner" relift_no_such_test_case; then
    exit 1
fi
[ ! -e "$work/absent" ]
if RELIFT_TEST_RESULT_FILE="$work" "$runner" runner_results_probe_pass; then
    exit 1
fi

mkdir "$work/receipts"
RELIFT_TEST_RECEIPTS_DIR="$work/receipts" "$runner" runner_results_probe_pass
rc=0
RELIFT_TEST_RECEIPTS_DIR="$work/receipts" RELIFT_TEST_RESULT_PROBE=1 "$runner" runner_results_probe_skip || rc=$?
[ "$rc" -eq 0 ]
set -- "$work/receipts/"*.plan
[ "$#" -eq 2 ] && [ -f "$1" ] && [ -f "$2" ] || exit 1
printf 'runner_results_probe_pass\nrunner_results_probe_skip\n' >"$work/want"
sort "$work/receipts/"*.plan >"$work/planned"
cmp "$work/want" "$work/planned"
printf 'runner_results_probe_pass\tpass\nrunner_results_probe_skip\tskip\n' >"$work/want"
sort "$work/receipts/"*.result >"$work/finished"
cmp "$work/want" "$work/finished"

mkdir "$work/crash-receipts"
rc=0
RELIFT_TEST_RECEIPTS_DIR="$work/crash-receipts" RELIFT_TEST_RESULT_PROBE=1 "$runner" runner_results_abnormal_child || rc=$?
[ "$rc" -eq 1 ]
printf 'runner_results_abnormal_child\n' >"$work/want"
cmp "$work/want" "$work/crash-receipts/"*.plan
set -- "$work/crash-receipts/"*.result
[ "$#" -eq 1 ] && [ -f "$1" ] && [ ! -s "$1" ] || exit 1

for code in 0 77; do
    mkdir "$work/premature-$code"
    rc=0
    RELIFT_TEST_RECEIPTS_DIR="$work/premature-$code" RELIFT_TEST_RESULT_PROBE=$code "$runner" runner_results_premature_exit || rc=$?
    [ "$rc" -eq 1 ]
    printf 'runner_results_premature_exit\n' >"$work/want"
    cmp "$work/want" "$work/premature-$code/"*.plan
    set -- "$work/premature-$code/"*.result
    [ "$#" -eq 1 ] && [ -f "$1" ] && [ ! -s "$1" ] || exit 1
done

mkdir "$work/relative-receipts"
(cd "$work"; RELIFT_TEST_RECEIPTS_DIR=relative-receipts RELIFT_TEST_ONE=flashwatch_threshold_numeric_validation "$runner")
printf 'flashwatch_threshold_numeric_validation\tpass\n' >"$work/want"
cmp "$work/want" "$work/relative-receipts/"*.result

mkdir "$work/reused-pid"
sh -ec '
    suite=${1##*/}
    printf "prior_invocation\n" >"$2/$suite.$$-0.plan"
    printf "prior_invocation\tpass\n" >"$2/$suite.$$-0.result"
    RELIFT_TEST_RECEIPTS_DIR=$2 exec "$1" runner_results_probe_pass
' sh "$runner" "$work/reused-pid"
printf 'prior_invocation\tpass\nrunner_results_probe_pass\tpass\n' >"$work/want"
sort "$work/reused-pid/"*.result >"$work/finished"
cmp "$work/want" "$work/finished"

if [ "$(uname -s)" = Linux ] && [ -r /proc/self/comm ]; then
    rc=0
    RELIFT_TEST_KLOG='sh -c "exit 7"' RELIFT_TEST_RESULT_FILE="$work/bad-log" \
        "$runner" runner_results_probe_pass 2>"$work/bad-log.err" || rc=$?
    [ "$rc" -eq 1 ]
    grep -F 'GPU fault check incomplete: RELIFT_TEST_KLOG exited with status 7' "$work/bad-log.err"
    printf 'runner_results_probe_pass\terror\n' >"$work/want"
    cmp "$work/want" "$work/bad-log"
    PATH="$work/missing" "$runner" runner_results_probe_pass 2>"$work/no-journal.err"
    grep -F 'GPU fault check incomplete: journalctl exited with status 127' "$work/no-journal.err"
    TMPDIR="$work" RELIFT_TEST_DIAG=private-value RELIFT_XID_DIAG=private-value UNRELATED_DIAG=private-value \
        RELIFT_TEST_KLOG='printf "1.25 k: NVRM: Xid (PCI:0000:01:00): 69, pid=1, name=elsewhere,\n" && :' \
        "$runner" runner_results_probe_pass 2>"$work/unmatched"
    grep -F 'unmatched NVIDIA Xid: time=1.250000000 pid=1 name=elsewhere comm=' "$work/unmatched"
    grep -E 'span pid=[0-9]+ start=[0-9]+\.[0-9]+ end=[0-9]+\.[0-9]+' "$work/unmatched"
    for key in RELIFT_TEST_DIAG RELIFT_XID_DIAG TMPDIR; do grep -qw "$key" "$work/unmatched"; done
    if grep -Eq 'private-value|UNRELATED_DIAG' "$work/unmatched"; then exit 1; fi
    rc=0
    RELIFT_XID_TEST_LOG="$work/log" RELIFT_TEST_KLOG='IFS= read -r xid < "$RELIFT_XID_TEST_LOG" && printf "%s\n" "$xid" && :' \
        RELIFT_TEST_RESULT_FILE="$work/xid" "$runner" runner_xid_probe_passes_slowly || rc=$?
    [ "$rc" -eq 1 ]
    printf 'runner_xid_probe_passes_slowly\tfail\n' >"$work/want"
    cmp "$work/want" "$work/xid"
fi
