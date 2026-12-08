#!/usr/bin/env bash
# Fails when a tracked file holds a merge conflict marker: a line that starts with
# `<<<<<<< `, `>>>>>>> ` or `||||||| ` (git's own markers, which no source here begins a line with).
# The middle marker `=======` alone on a line is not looked for: it is also a Markdown or
# reStructuredText heading underline, and a conflict always has the other markers with it.
# Usage: conflict-markers.sh [REV]   (REV: check that commit's tree instead of the working tree)
set -eu
rev=${1:-}
cd "$(git rev-parse --show-toplevel)"
if [ -n "$rev" ]; then
  hits=$(git grep -n -I -E '^(<<<<<<<|>>>>>>>|\|\|\|\|\|\|\|)( |$)' "$rev" -- || true)
else
  hits=$(git grep -n -I -E '^(<<<<<<<|>>>>>>>|\|\|\|\|\|\|\|)( |$)' -- || true)
fi
if [ -n "$hits" ]; then
  printf '%s\n' "$hits" | cut -c1-160 >&2
  echo "conflict-markers.sh: the lines above are merge conflict markers; resolve the conflict" >&2
  exit 1
fi
echo "conflict-markers.sh: no conflict markers"
