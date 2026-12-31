#!/usr/bin/env bash
# Lint every workflow file, check that every script under scripts/ that
# has a shebang is executable in git, and check that all.sh stops its jobs
# when it is signaled (all-stops.sh), and that a test step that runs 0 tests
# fails (zero-tests-self.sh).
. "$(dirname "$0")/lib.sh"

dir="$CI_WORK/actionlint-$ACTIONLINT_VERSION"
fetch "https://github.com/rhysd/actionlint/releases/download/v$ACTIONLINT_VERSION/actionlint_${ACTIONLINT_VERSION}_linux_amd64.tar.gz" \
  "$ACTIONLINT_SHA256" "$dir/actionlint.tgz"
[ -x "$dir/actionlint" ] || tar -xzf "$dir/actionlint.tgz" -C "$dir" actionlint
"$dir/actionlint" -shellcheck= -color

scripts/ci/script-modes-test.sh
scripts/ci/script-modes.sh
python3 -I scripts/ci/test_corpus_artifacts.py
python3 -I scripts/ci/test_cross_mode.py
python3 -IB scripts/ci/test_dev_stage.py
python3 -I scripts/ci/test_linux_harness.py
python3 -I scripts/ci/test_conflict_markers.py
python3 -I scripts/ci/conflict_markers.py

scripts/ci/all-stops.sh
scripts/ci/workflow-pins-test.sh
scripts/ci/release-workflows-test.sh
bash scripts/ci/test_release_preflight.sh
python3 -I scripts/ci/test_launcher_release_ready.py
python3 -I scripts/ci/test_release_manifest.py
python3 -I scripts/ci/test_mirror_index.py
python3 -I scripts/ci/test_coverage_generate.py
python3 -EB scripts/ci/test_mirror_index_publish.py
python3 -IB launcher/web/tests/test_release.py
python3 -B launcher/test_release.py
python3 -I scripts/ci/test_wasm_runtime_pack.py
python3 -I scripts/ci/test_wasm_runtime_release.py
python3 -I scripts/ci/test_native_runtime_release.py
python3 -I scripts/ci/test_script_prerequisites.py
python3 -B scripts/ci/test_android_toolchain_pins.py
python3 -I scripts/ci/test_ios_deps.py
python3 -I scripts/ci/test_mac_cache_floor.py
python3 -I scripts/ci/test_switch_block_trace.py
python3 -I scripts/ci/test_vk_capture_clock.py
python3 -I scripts/ci/test_wasm_runtime_notices.py
if [ "$(uname -s)" = Linux ]; then
  python3 -I scripts/ci/test_private_desktop.py
fi
python3 -I scripts/ci/package_notices.py --check
python3 -I scripts/ci/test_package_notices.py
python3 -I scripts/ci/test_appimage_notices.py
python3 -IB scripts/ci/test_appimage_runtime_delivery.py
python3 -I scripts/ci/test_launcher_notices.py
python3 -I scripts/ci/test_launcher_macos_notices.py
python3 -IB launcher/test_apple_package.py
python3 -B launcher/test_windows_package.py
python3 -B launcher/test_windows_restart.py \
  WindowsRestart.test_restart_uses_release_assets WindowsRestart.test_windows_build_requires_preflight
scripts/ci/test_release_extras.sh
scripts/ci/fetch-test.sh
python3 -IB scripts/ci/test_video_sources.py
scripts/ci/zero-tests-log-test.sh
scripts/ci/zero-tests-self.sh
