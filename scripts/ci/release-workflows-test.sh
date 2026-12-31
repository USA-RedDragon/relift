#!/usr/bin/env bash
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
cli_tag="github.event_name == 'push' && startsWith(github.ref, 'refs/tags/cli-v')"
cli_check="github.event_name == 'pull_request' || (github.event_name == 'push' && github.ref == 'refs/heads/main')"
cli_long_job=desktop
cli_limit='${{ (('"$cli_tag"') || github.event_name == '\''workflow_dispatch'\'') && 45 || 15 }}'

check_limits() {
  awk -v long_job="${2:-}" -v long_limit="${3:-}" '
    /^jobs:$/ { jobs = 1 }
    jobs && /^  [a-z0-9_-]+:$/ { job = substr($1, 1, length($1)-1); declared[job]++ }
    jobs && /^    timeout-minutes:/ {
      limit = substr($0, length("    timeout-minutes: ")+1)
      limits[job]++
      if (job == long_job ? limit != long_limit : limit !~ /^(1[0-5]|[1-9])$/) {
        print FILENAME ": " job ": unexpected timeout-minutes: " limit > "/dev/stderr"
        bad = 1
      }
    }
    END {
      for (job in declared) if (limits[job] != 1 || declared[job] != 1) {
        print FILENAME ": " job ": expected exactly one timeout-minutes" > "/dev/stderr"
        bad = 1
      }
      if (!jobs || (long_job && !(long_job in declared))) bad = 1
      exit bad
    }
  ' "$1"
}

check_cli() {
  local file=$1
  check_limits "$file" "$cli_long_job" "$cli_limit" || fail "CLI job timeout policy"
  awk -v tag="$cli_tag" -v check="$cli_check" '
    /^  workflow_dispatch:$/ && !jobs { dispatch++ }
    /^jobs:$/ { jobs = 1 }
    jobs && /^  [a-z0-9_-]+:$/ { job = substr($1, 1, length($1)-1); step = "" }
    /^      - / { step = $0; profile_gate = 0 }
    $0 == "        if: " check && step == "      - &cli-check-profile" { profile_gate = 1 }
    /CARGO_PROFILE_RELEASE_/ {
      if (!profile_gate || job != "crates") bad = 1
      if ($0 == "          echo '\''CARGO_PROFILE_RELEASE_LTO=off'\'' >> \"$GITHUB_ENV\"") lto++
      if ($0 == "          echo '\''CARGO_PROFILE_RELEASE_OPT_LEVEL=0'\'' >> \"$GITHUB_ENV\"") opt++
      if ($0 == "          echo '\''CARGO_PROFILE_RELEASE_CODEGEN_UNITS=256'\'' >> \"$GITHUB_ENV\"") units++
      overrides++
    }
    $0 == "      - *cli-check-profile" { profile_reuse[job]++ }
    $0 == "        if: " tag && job == "relift" && step == "      - name: Decide whether to sign" { sign++ }
    $0 == "        if: " tag && job == "desktop" && step == "      - name: Upload the desktop release binary" { upload++ }
    /^    if:/ { job_if[job]++ }
    $0 == "    if: " tag { gated[job]++ }
    END {
      if (dispatch != 1 || job_if["desktop"]) {
        print "CLI desktop build must run on CI, tag pushes and manual rehearsal" > "/dev/stderr"; exit 1
      }
      if (bad || lto != 1 || units != 1 || opt != 1 || overrides != 3 || profile_reuse["relift"] != 1 || profile_reuse["desktop"] != 1) {
        print "CLI cheap profile must be scoped to non-tag CI builds" > "/dev/stderr"; exit 1
      }
      if (sign != 1 || upload != 1 || gated["components"] != 1 || gated["publish"] != 1 || job_if["components"] != 1 || job_if["publish"] != 1) {
        print "CLI signing and publishing must require a cli-v* tag push" > "/dev/stderr"; exit 1
      }
    }
  ' "$file" || fail "CLI event policy"
}

check_cli release-cli.yaml
for f in release-runtime.yaml launcher.yaml launcher-web.yaml release-wasi-cli.yaml mirror-index.yaml appimage-runtime.yaml cross.yaml; do
  check_limits "$f" || fail "$f: every job must have timeout-minutes <= 15"
done

cli_fixture=$(mktemp -d)
trap 'rm -rf -- "$cli_fixture"' EXIT
reject_cli() {
  local name=$1 expected=$2 old=$3 new=$4 scope=${5:-} output
  awk -v old="$old" -v new="$new" -v scope="$scope" '
    /^  [a-z0-9_-]+:$/ { job = $1 }
    !changed && $0 == old && (!length(scope) || job == scope ":") { print new; changed=1; next }
    { print }
    END { exit !changed }
  ' release-cli.yaml > "$cli_fixture/release-cli.yaml" || fail "$name: mutation did not match"
  if output=$(check_cli "$cli_fixture/release-cli.yaml" 2>&1); then
    fail "$name: unsafe workflow passed"
  fi
  grep -Fq "$expected" <<< "$output" || fail "$name: unexpected failure: $output"
  printf 'CLI policy rejected: %s\n' "$name"
}
reject_cli 'second long CLI job' 'notices: unexpected timeout-minutes' '    timeout-minutes: 15' '    timeout-minutes: 45'
reject_cli 'long timeout on pull requests' "$cli_long_job: unexpected timeout-minutes" \
  "    timeout-minutes: $cli_limit" '    timeout-minutes: ${{ github.event_name == '\''pull_request'\'' && 45 || 15 }}'
reject_cli 'cheap profile on a tag' 'CLI cheap profile' "        if: $cli_check" "        if: $cli_tag"
reject_cli 'long timeout on a main push' "$cli_long_job: unexpected timeout-minutes" \
  "    timeout-minutes: $cli_limit" '    timeout-minutes: ${{ github.ref == '\''refs/heads/main'\'' && 45 || 15 }}'
reject_cli 'publishing from a rehearsal' 'CLI signing and publishing' \
  "    if: $cli_tag" "    if: ($cli_tag) || github.event_name == 'workflow_dispatch'" publish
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
