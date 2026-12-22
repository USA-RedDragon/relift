#!/usr/bin/env bash
# Check both the mode and the first line as recorded in Git, not on disk.
set -euo pipefail
git ls-files --stage -z -- scripts | (
  missing=0
  while IFS= read -r -d '' entry; do
    read -r mode oid _ <<<"${entry%%$'\t'*}"
    [ "$mode" != 100755 ] || continue
    path=${entry#*$'\t'}
    # Consume the whole blob so pipefail still reports Git errors, not SIGPIPE.
    first=$(git cat-file blob "$oid" | sed -n '1p')
    # A shebang needs an interpreter; Rust inner attributes (#![...]) aren't one.
    if [[ $first =~ ^'#!'[[:blank:]]*[^[:space:]] && ! $first =~ ^'#!'[[:blank:]]*'[' ]]; then
      echo "error: $path has a shebang but is not executable in git" >&2
      missing=1
    fi
  done
  exit "$missing"
)
