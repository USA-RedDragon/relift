#!/bin/sh
set -eu
runner=$1
work=$(mktemp -d "${TMPDIR:-/tmp}/relift-runner-results.XXXXXX")
trap 'rm -rf -- "$work"' EXIT
unset RELIFT_TEST_ONE RELIFT_TEST_NOFORK RELIFT_TEST_RESULT_FILE RELIFT_VK_REQUIRE RELIFT_TEST_KLOG RELIFT_TEST_XID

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

if [ "$(uname -s)" = Linux ] && [ -r /proc/self/comm ]; then
    cat >"$work/klog" <<'EOF'
awk -v t="$1" 'BEGIN { printf "%.6f k: NVRM: Xid (PCI:0000:01:00): 69, pid=1, name=%s,\n", t + 0.15, ENVIRON["RELIFT_RESULTS_TEST_COMM"] }'
EOF
    rc=0
    RELIFT_RESULTS_TEST_COMM="$(basename "$runner" | cut -c1-15)" RELIFT_TEST_KLOG="sh '$work/klog'" \
        RELIFT_TEST_RESULT_FILE="$work/xid" "$runner" runner_xid_probe_passes_slowly || rc=$?
    [ "$rc" -eq 1 ]
    printf 'runner_xid_probe_passes_slowly\tfail\n' >"$work/want"
    cmp "$work/want" "$work/xid"
fi
