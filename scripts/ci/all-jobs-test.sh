#!/usr/bin/env bash
# The job list of all.sh must name every job once, and every tests-workspace-PART on Linux
# must have its mac-tests-workspace-PART twin (a part added to one list and not the other
# once left the Mac without a Wii boot test, and a Linux job twice).
. "$(dirname "$0")/lib.sh"
# all.sh exits 2 and prints the job list when no job matches the name given.
asked=$(CI_MAC= CI_MIN_FREE_GB=0 CI_WORK="$CI_WORK/all-jobs-test" CARGO_TARGET_DIR="$CI_WORK/all-jobs-test/target" \
  scripts/ci/all.sh no-such-job 2>&1 || true)
list=$(printf '%s\n' "$asked" | sed -n 's/^no job matches no-such-job; the jobs are: //p' | tr ' ' '\n')
[ -n "$list" ] || { echo "all-jobs-test: could not read the job list" >&2; exit 1; }
dups=$(printf '%s\n' "$list" | sort | uniq -d)
[ -z "$dups" ] || { echo "all-jobs-test: jobs listed twice: $dups" >&2; exit 1; }
for j in $(printf '%s\n' "$list" | grep '^tests-workspace-'); do
  part=${j#tests-workspace-}
  printf '%s\n' "$list" | grep -qx "mac-tests-workspace-$part" || { echo "all-jobs-test: $j has no mac-tests-workspace-$part" >&2; exit 1; }
done
echo "all-jobs-test: ok"
