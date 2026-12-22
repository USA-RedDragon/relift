#!/usr/bin/env bash
# Exercise the Git index, including changes that aren't in the working tree.
. "$(dirname "$0")/lib.sh"
check=$ROOT/scripts/ci/script-modes.sh
work=$(mktemp -d "$CI_WORK/script-modes.XXXXXXXX")
work=$(cd "$work" && pwd)
trap 'rm -rf "$work"' EXIT
unset GIT_DIR GIT_WORK_TREE GIT_INDEX_FILE GIT_OBJECT_DIRECTORY GIT_COMMON_DIR
cd "$work"
git init -q
mkdir scripts
printf '%s\n' '#![no_std]' >scripts/worker.rs
printf '%s\n' '#!   ' >scripts/empty
printf '%s\n' '#!/bin/sh' >scripts/tool
git add --chmod=-x scripts
git update-index --chmod=+x scripts/tool
bash "$check"

# No extension exemption, no interpreter allowlist, no reliance on disk mode.
printf '%s\n' '#! /usr/bin/env -S python3 -I' >'scripts/with space.rs'
printf '%s\n' '#!/custom/tool' >scripts/other
git add --chmod=-x 'scripts/with space.rs' scripts/other
chmod +x scripts/other
printf '%s\n' '# no longer a script on disk' >scripts/other
if output=$(bash "$check" 2>&1); then
  echo 'error: non-executable scripts passed the mode check' >&2
  exit 1
fi
grep -Fq 'scripts/with space.rs' <<<"$output"
grep -Fq 'scripts/other' <<<"$output"
echo 'script-modes-test: ok'
