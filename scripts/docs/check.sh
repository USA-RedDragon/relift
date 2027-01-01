#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
docgen=$(sed -n 's/^  docgen: //p' .docgen.yaml)
[ -n "$docgen" ] || { echo ".docgen.yaml has no docgen var" >&2; exit 1; }

scratch=$(mktemp -d)
trap 'rm -rf "$scratch"' EXIT
pages=(
  runtime/third_party/h263-rs-yuv/LICENSE.md
  runtime/third_party/ruffle/LICENSE.md
  runtime/third_party/ruffle/core/src/avm2/optimizer/README.md
)
cp "$(git rev-parse --git-path index)" "$scratch/index"
export GIT_INDEX_FILE="$scratch/index"
git update-index --force-remove -- "${pages[@]}"
printf '/%s\n' "${pages[@]}" >"$scratch/excludes"
n=${GIT_CONFIG_COUNT:-0}
export GIT_CONFIG_COUNT=$((n + 1)) "GIT_CONFIG_KEY_$n=core.excludesFile" "GIT_CONFIG_VALUE_$n=$scratch/excludes"
go run "github.com/USA-RedDragon/docgen@$docgen" check -diff "$@"
