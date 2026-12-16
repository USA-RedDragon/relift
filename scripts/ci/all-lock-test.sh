#!/usr/bin/env bash
# Two all.sh runs must not share one CI_WORK: the second clears the first's job statuses. With
# the lock held by another process, all.sh must refuse with status 97 and leave the statuses
# alone; with the lock free it must go on (here to "no job matches", status 2).
. "$(dirname "$0")/lib.sh"
work=$(mktemp -d "$CI_WORK/all-lock-test.XXXXXXXX")
holder=
trap '[ -z "$holder" ] || kill "$holder" 2>/dev/null; rm -rf "$work"' EXIT
mkdir -p "$work/logs"
echo "lint ok 1s" >"$work/logs/lint.status"
run() { CI_WORK=$work CARGO_TARGET_DIR=$work/target CI_MIN_FREE_GB=0 CI_MAC= scripts/ci/all.sh no-such-job >"$work/out" 2>&1; }
# The holder takes the lock itself and says so on a pipe, so no polling is needed.
mkfifo "$work/ready"
( exec 8>"$work/all.lock"; flock 8; echo held >"$work/ready"; exec tail -f /dev/null ) &
holder=$!
read -r _ <"$work/ready"
status=0
run || status=$?
[ "$status" -eq 97 ] || { echo "all-lock-test: a second run exited $status, want 97" >&2; cat "$work/out" >&2; exit 1; }
[ -f "$work/logs/lint.status" ] || { echo "all-lock-test: the refused run cleared the statuses" >&2; exit 1; }
kill "$holder"
wait "$holder" 2>/dev/null || true
holder=
status=0
run || status=$?
[ "$status" -eq 2 ] || { echo "all-lock-test: with the lock free it exited $status, want 2" >&2; cat "$work/out" >&2; exit 1; }
echo "all-lock-test: ok"
