#!/usr/bin/env bash
# No workflow downloads a moving target: a release URL names a fixed tag and the
# bytes are checked against a pinned digest.
set -euo pipefail
cd "$(dirname "$0")/../../.github/workflows"
bad=$(grep -nE 'releases/(download/(continuous|latest|nightly)/|latest/download/)' ./*.yaml || true)
if [ -n "$bad" ]; then
  echo "error: a workflow downloads a moving release:" >&2
  echo "$bad" >&2
  exit 1
fi
grep -q 'appimagetool/releases/download/1\.9\.1/' launcher.yaml
for digest in ed4ce84f0d9caff66f50bcca6ff6f35aae54ce8135408b3fa33abfc3cb384eb0 \
  f0837e7448a0c1e4e650a93bb3e85802546e60654ef287576f46c71c126a9158; do
  grep -q "$digest" launcher.yaml
done
echo "workflow-pins-test: ok"
