#!/usr/bin/env bash
# Fails when a tracked file matches .gitignore: such a file was added with `git add -f`, and the ignore rule
# says it does not belong in the repository (for example .work/, the agents' local notes).
# Usage: ignored-tracked.sh
set -eu
cd "$(git rev-parse --show-toplevel)"
hits=$(git ls-files -ci --exclude-standard)
if [ -n "$hits" ]; then
  printf '%s\n' "$hits" >&2
  echo "ignored-tracked.sh: the files above are tracked but .gitignore ignores them; git rm --cached them" >&2
  exit 1
fi
echo "ignored-tracked.sh: no tracked file is ignored"
