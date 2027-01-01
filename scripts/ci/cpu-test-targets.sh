#!/usr/bin/env bash
. "$(dirname "$0")/lib.sh"

disabled=$(meta_jq '.workspace_root as $root | .packages[] | select(.manifest_path | startswith($root + "/cpus/")) |
  .targets[] | select(.test == false and (.kind[0] == "lib" or .kind[0] == "bin" or .kind[0] == "test")) | .src_path')
failed=0
while read -r source; do
  case $source in
    */src/lib.rs) files=(--include='*.rs' --exclude=main.rs --exclude-dir=bin "${source%/*}") ;;
    */src/main.rs) files=(--include='*.rs' --exclude=lib.rs --exclude-dir=bin "${source%/*}") ;;
    *) files=("$source") ;;
  esac
  if grep -rnE '^[[:space:]]*#[[:space:]]*\[[[:space:]]*([[:alnum:]_]+::)*test[[:space:]]*[] (]' "${files[@]}"; then
    echo "${source#"$ROOT"/}: test = false hides CPU tests" >&2
    failed=1
  else
    [[ $? == 1 ]] || exit 1
  fi
done <<<"$disabled"
exit "$failed"
