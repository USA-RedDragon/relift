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
grep -q 'tags: \["cli-wasi-v\*"\]' release-wasi-cli.yaml || fail "release-wasi-cli.yaml must trigger on cli-wasi-v*"
for f in release-cli.yaml release-runtime.yaml launcher.yaml launcher-web.yaml release-wasi-cli.yaml mirror-index.yaml appimage-runtime.yaml; do
  jobs=$(grep -cE '^  [a-z0-9-]+:$' <(sed -n '/^jobs:/,$p' "$f"))
  limits=$(grep -cE '^    timeout-minutes: (1[0-5]|[1-9])$' "$f")
  [ "$jobs" -eq "$limits" ] || fail "$f: $jobs jobs but $limits with timeout-minutes <= 15"
done
for f in release-cli.yaml release-runtime.yaml; do
  grep -q 'GITHUB_REF_NAME == \*-v\*-\*' "$f" || fail "$f: prerelease test must look after the -v"
  grep -q 'manifest.json SHA256SUMS' "$f" || fail "$f: manifest.json must be published"
done
for f in release-cli.yaml release-runtime.yaml; do
  grep -q 'release-extras.sh verify-tag' "$f" || fail "$f: signed tag verification is missing"
  grep -q 'release-extras.sh stage-mirror' "$f" || fail "$f: strict signed mirror stage is missing"
  grep -Fqx '          scripts/ci/release-extras.sh stage-mirror "$GITHUB_REF_NAME" dist --create-only' "$f" || fail "$f: signed tag mirror must use conditional creates"
  grep -q -- '--notes-file' "$f" || fail "$f: release notes must come from commit subjects"
  ! grep -q -- '--generate-notes' "$f" || fail "$f: --generate-notes is replaced"
  verify=$(grep -n 'release-extras.sh verify-tag' "$f" | head -1 | cut -d: -f1)
  stage=$(grep -n 'release-extras.sh stage-mirror' "$f" | head -1 | cut -d: -f1)
  publish=$(grep -n 'gh release create' "$f" | head -1 | cut -d: -f1)
  [ "$verify" -lt "$stage" ] && [ "$stage" -lt "$publish" ] || fail "$f: verify then stage then publish"
done
! grep -q 'runtime-\*-\*' release-cli.yaml || fail "the CLI release must not carry runtimes"
grep -q 'tags: \["toolchain-llvm-wasm-v\*"\]' llvm-wasm.yaml || fail "LLVM must accept independently versioned tags"
paths=$(sed -n '/^    paths:$/,/^permissions:/p' llvm-wasm.yaml | grep '^      - ')
[ "$paths" = $'      - scripts/toolchain/llvm-wasm/pins.env\n      - scripts/toolchain/llvm-wasm/patches/*.patch' ] || fail "LLVM must build only on pin or patch changes"
[ "$(grep -cE '^    timeout-minutes: ([2-9][0-9]|1[6-9]|[1-9][0-9]{2})$' llvm-wasm.yaml)" -eq 1 ] || fail "LLVM may have only one long job"
! grep -q 'gh api .*git/refs.*-f' llvm-wasm.yaml || fail "LLVM workflow must not create tags"
grep -q 'release-extras.sh verify-tag' llvm-wasm.yaml || fail "LLVM must check the annotated tag signature"
grep -q 'release-extras.sh stage-mirror' llvm-wasm.yaml || fail "LLVM must stage the signed mirror copy"
grep -q 'gh release create .*--verify-tag' llvm-wasm.yaml || fail "LLVM must use an existing release tag"
# Check the exact command in the same job, before the first external transfer.
check_between() {
  local file=$1 assembled=$2 command=$3 boundary=${4:-uses: actions/upload-artifact@}
  awk -v assembled="$assembled" -v command="$command" -v boundary="$boundary" '
    ready && /^  [a-z0-9-]+:$/ { exit }
    index($0, assembled) { ready = 1; checked = 0 }
    ready && $0 == command { checked = 1 }
    ready && index($0, boundary) { reached = 1; exit }
    END { exit !(checked && reached) }
  ' "$file" || fail "$file: require $command after $assembled and before $boundary"
}
check_scan() {
  check_between "$1" "$2" "        run: bash scripts/ci/keyguard.sh $3"
}
check_scan release-cli.yaml 'rust_notices.py target/relift-cli-LICENSE.txt' 'target/relift-cli-LICENSE.txt target/rust-toolchain-notices'
check_between release-cli.yaml 'tar -cf "$RUNNER_TEMP/release-crates.tar" target' '      - run: bash scripts/ci/keyguard.sh "$RUNNER_TEMP/release-crates.tar"'
check_between release-cli.yaml 'Name the executable for the launcher' '      - run: bash scripts/ci/keyguard.sh "relift-${{ matrix.host }}${{ matrix.suffix }}"'
check_between launcher.yaml 'ditto -c -k --keepParent relift.app "dist/$FILE"' '      - run: bash ../scripts/ci/keyguard.sh dist'
check_between launcher.yaml 'bash android/package.sh' '      - run: bash ../scripts/ci/keyguard.sh "$FILE"'
build='        run: cargo build --locked --release -p relift-keyguard'
check_between release-cli.yaml '  relift:' "$build" 'Import the Developer ID'
check_between launcher.yaml '  sign:' "$build" 'Import the Developer ID'
check_between release-cli.yaml 'ditto -c -k --keepParent "$dist" "$zip"' '          target/release/relift-keyguard "$zip"' 'xcrun notarytool submit "$zip"'
check_between launcher.yaml 'ditto -c -k --keepParent relift.app submission.zip' '          target/release/relift-keyguard submission.zip' 'xcrun notarytool submit submission.zip'
check_between launcher.yaml 'ditto -c -k --keepParent relift.app "$FILE"' '          target/release/relift-keyguard "$FILE"'
check_scan release-cli.yaml 'release-components.sh cli ' 'dist signed'
check_scan release-runtime.yaml 'release_manifest.py verify-runtime "$TAG" ' '"$RUNNER_TEMP/dist"'
check_scan launcher.yaml '--seal dist' 'dist'
check_scan llvm-wasm.yaml 'out=$WORK/out/release' '"$WORK/out/release"'
check_scan appimage-runtime.yaml '--dir "$RUNNER_TEMP/appimage-runtime"' '"$RUNNER_TEMP/appimage-runtime"'
check_scan release-wasi-cli.yaml '--tag "$GITHUB_REF_NAME" --dir dist' 'dist'
check_scan launcher-web.yaml 'launcher/target/wasm32-unknown-unknown/release/relift-launcher.wasm' '"$RUNNER_TEMP/browser-pkg"'
check_between launcher-web.yaml 'release.py stage' '          bash scripts/ci/keyguard.sh "$RUNNER_TEMP/browser-site"'
check_scan ci.yaml 'run: scripts/ci/docs.sh' 'artifacts/docs-site'
check_between ci.yaml 'run: scripts/ci/docs.sh' '        run: bash scripts/ci/keyguard.sh artifacts/docs-site' 'uses: actions/upload-pages-artifact@'
check_between launcher.yaml '--verify-manifest dist' '          bash scripts/ci/keyguard.sh dist' 'gh release create'
echo "release-workflows-test: ok"
