#!/usr/bin/env bash
# Lint every workflow file, check that every script under scripts/ that
# starts with #! is executable in git, and check that all.sh stops its jobs
# when it is signaled (all-stops.sh), and that a test step that runs 0 tests
# fails (zero-tests-self.sh).
. "$(dirname "$0")/lib.sh"

dir="$CI_WORK/actionlint-$ACTIONLINT_VERSION"
fetch "https://github.com/rhysd/actionlint/releases/download/v$ACTIONLINT_VERSION/actionlint_${ACTIONLINT_VERSION}_linux_amd64.tar.gz" \
  "$ACTIONLINT_SHA256" "$dir/actionlint.tgz"
[ -x "$dir/actionlint" ] || tar -xzf "$dir/actionlint.tgz" -C "$dir" actionlint
"$dir/actionlint" -shellcheck= -color

missing=0
while read -r mode _ _ path; do
  if [ "$mode" != 100755 ] && [ "$(head -c2 "$path")" = '#!' ]; then
    echo "error: $path starts with #! but is not executable in git" >&2
    missing=1
  fi
done < <(git ls-files -s -- scripts)
[ "$missing" = 0 ]

scripts/ci/all-stops.sh
scripts/ci/workflow-pins-test.sh
scripts/ci/release-workflows-test.sh
python3 -I scripts/ci/test_release_manifest.py
python3 -I scripts/ci/test_wasm_runtime_pack.py
python3 -I scripts/ci/test_script_prerequisites.py
python3 -I scripts/ci/package_notices.py --check
python3 -I scripts/ci/test_package_notices.py
python3 -I scripts/ci/test_launcher_notices.py
python3 -I scripts/ci/test_launcher_macos_notices.py
scripts/ci/test_release_extras.sh
scripts/ci/fetch-test.sh
scripts/ci/zero-tests-log-test.sh
scripts/ci/zero-tests-self.sh
