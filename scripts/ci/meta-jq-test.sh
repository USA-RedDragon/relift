#!/usr/bin/env bash
# The test-listing scripts must stop when jq fails (a jq that cannot load its library) or lists
# nothing, instead of running with an empty list, which cargo reads as "the whole package".
# jq here is a stub; each script must exit nonzero before it starts any cargo test.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
work=$(mktemp -d "${CI_WORK:-${TMPDIR:-$HOME/.cache}}/meta-jq-test.XXXXXX") || exit 1
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/broken" "$work/empty"
printf '#!/bin/sh\necho "jq: error while loading shared libraries: libjq.so.1" >&2\nexit 127\n' > "$work/broken/jq"
printf '#!/bin/sh\ncat >/dev/null\nexit 0\n' > "$work/empty/jq"
chmod +x "$work/broken/jq" "$work/empty/jq"
fail=0
for kind in broken empty; do
  for script in tests-relift.sh tests-relift-e2e.sh tests-workspace.sh tests-workspace-part.sh; do
    arg=
    case $script in
      tests-relift.sh) arg=1 ;;
      tests-relift-e2e.sh) arg=tiny ;;
      tests-workspace.sh | tests-workspace-part.sh) arg=gc ;;
    esac
    out=$(cd "$root" && PATH="$work/$kind:$PATH" CI_WORK="$work/ci" bash "scripts/ci/$script" $arg 2>&1)
    status=$?
    if [ "$status" -eq 0 ] || printf '%s' "$out" | grep -q 'Running \|Compiling '; then
      echo "meta-jq-test: $script with a $kind jq exited $status or started cargo tests" >&2
      printf '%s\n' "$out" | tail -5 >&2
      fail=1
    fi
  done
done
[ "$fail" -eq 0 ] && echo "meta-jq-test: ok"
exit "$fail"
