#!/usr/bin/env bash
# No build log may be tracked: a *.log at the repo root (mk.log, once added by a Wii commit) is scratch
# output. ignored-tracked.sh catches only what .gitignore names, so this lists tracked *.log files itself.
# The check runs on this repository, and on a throwaway one that tracks a log, which it must refuse.
. "$(dirname "$0")/lib.sh"
check() { ! git -C "$1" ls-files | grep -E '\.log$'; }
check "$ROOT" || { echo "tracked-logs-test: the files above are tracked build logs; git rm them" >&2; exit 1; }
work=$(mktemp -d "$CI_WORK/tracked-logs-test.XXXXXXXX")
trap 'rm -rf "$work"' EXIT
git -C "$work" init -q
printf 'x\n' >"$work/mk.log"
git -C "$work" add mk.log
if check "$work" >/dev/null; then
  echo "tracked-logs-test: a tracked mk.log was not caught" >&2
  exit 1
fi
echo "tracked-logs-test: ok"
