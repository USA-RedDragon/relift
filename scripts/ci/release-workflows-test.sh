#!/usr/bin/env bash
# Every component releases from its own tag prefix; nothing reacts to a bare v*
# tag, and every job of a release workflow stays under 15 minutes.
set -euo pipefail
cd "$(dirname "$0")/../../.github/workflows"
fail() { echo "error: $*" >&2; exit 1; }
if grep -nE 'tags: *\[ *"v\*"|refs/tags/v[^a-z]|refs/tags/v.?\)' ./*.yaml; then
  fail "a workflow still reacts to a bare v* tag"
fi
grep -q 'tags: \["cli-v\*"\]' release-cli.yaml || fail "release-cli.yaml must trigger on cli-v*"
grep -q 'tags: \["runtime-\*-v\*"\]' release-runtime.yaml || fail "release-runtime.yaml must trigger on runtime-*-v*"
grep -q 'tags: \["launcher-v\*"\]' launcher.yaml || fail "launcher.yaml must trigger on launcher-v*"
for f in release-cli.yaml release-runtime.yaml launcher.yaml; do
  jobs=$(grep -cE '^  [a-z0-9-]+:$' <(sed -n '/^jobs:/,$p' "$f"))
  limits=$(grep -cE '^    timeout-minutes: (1[0-5]|[1-9])$' "$f")
  [ "$jobs" -eq "$limits" ] || fail "$f: $jobs jobs but $limits with timeout-minutes <= 15"
done
for f in release-cli.yaml release-runtime.yaml; do
  grep -q 'GITHUB_REF_NAME == \*-v\*-\*' "$f" || fail "$f: prerelease test must look after the -v"
  grep -q 'manifest.json SHA256SUMS' "$f" || fail "$f: manifest.json must be published"
done
for f in release-cli.yaml release-runtime.yaml; do
  grep -q 'release-extras.sh upload' "$f" || fail "$f: the mirror upload step is missing"
  grep -q 'release-extras.sh sign' "$f" || fail "$f: the manifest signing step is missing"
  grep -q -- '--notes-file' "$f" || fail "$f: release notes must come from commit subjects"
  ! grep -q -- '--generate-notes' "$f" || fail "$f: --generate-notes is replaced"
  # the upload must come before the release is created
  [ "$(grep -n 'release-extras.sh upload' "$f" | head -1 | cut -d: -f1)" -lt "$(grep -n 'gh release create' "$f" | head -1 | cut -d: -f1)" ] || fail "$f: upload before the release"
done
! grep -q 'runtime-\*-\*' release-cli.yaml || fail "the CLI release must not carry runtimes"
echo "release-workflows-test: ok"
