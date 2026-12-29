#!/usr/bin/env bash
# Build the C runtime and run its tests with the default layout, simulated
# 16 KiB host pages (Linux), the 36-bit layout, and the gdb frame filter when
# gdb is present. One argument picks a part (the Linux jobs run them apart, each under the time limit
# cold): default (the default layout, the host checks, the no-stub build, the tools, gdb), pages16 (the
# simulated 16 KiB host pages) or bits36 (the 36-bit layout); no argument, or all, runs every part.
# Usage: runtime-tests.sh [default|pages16|bits36|all]
. "$(dirname "$0")/lib.sh"

part=${1:-all}
case $part in
  default | pages16 | bits36 | switch | all) ;;
  *) echo "usage: runtime-tests.sh [default|pages16|bits36|switch|all]" >&2; exit 2 ;;
esac
want() { [ "$part" = all ] || [ "$part" = "$1" ]; }

# Apple's linker refuses the weak references gcmain.c makes to the GameCube GPU front end, so on macOS the
# runtime's GameCube test programs link gpus/flipperc built for the host (ELF and PE linkers take them unresolved).
flipperc=()
if [ "$(uname -s)" = Darwin ]; then
  cargo build --release --locked --quiet --manifest-path gpus/flipperc/Cargo.toml --target-dir "$CI_WORK/flipperc-host"
  flipperc=(FLIPPERC_LIB="$CI_WORK/flipperc-host/release/librelift_gpu_flipperc.a")
fi

jobs=${CI_JOBS:-2}
if [ "$part" = switch ]; then
  make -C runtime ${flipperc[@]+"${flipperc[@]}"} -j"$jobs" CC=clang build/host/switch_tests
  rc=0
  for filter in nvn_ ""; do
    (cd runtime && build/host/switch_tests $filter) || rc=1
  done
  exit $rc
fi
# all.sh runs the parts at once: pages16 and bits36 build in folders of their own, or their makes race on
# build/host's archives with default's.
build=()
case $part in pages16 | bits36) build=(BUILD="build/host-$part") ;; esac
if want default && [ "$(uname -s)" = Linux ]; then
  cargo test --locked -j "$jobs" -p relift-emit --test check
  make -C runtime switch-nvn-warm-memory-test CC=clang
fi
make -C runtime ${flipperc[@]+"${flipperc[@]}"} ${build[@]+"${build[@]}"} -j"$jobs" CC=clang
if want default; then
make -C runtime ${flipperc[@]+"${flipperc[@]}"} test CC=clang
if [ "$(uname -s)" = Linux ]; then
  time make -C runtime -j"$jobs" CC=clang test-linux-mq-wake
fi
python3 -I runtime/guests/gc/tests/test_run_gxvk_token.py
python3 -I runtime/guests/ps1/tests/test_gpu_ref_outcomes.py runtime/build/host/ps1_tests
# The same Switch tests with no Vulkan loader, as on a hosted runner without a GPU stack: a test that needs a
# host device must skip, not stop on a worker (a host with a device or MoltenVK hides that).
env -u RELIFT_VK_REQUIRE RELIFT_VIDEO=headless RELIFT_REPORT_DIR="$PWD/runtime/build/host/reports" \
  RELIFT_VULKAN_LIBRARY=/nonexistent/libvulkan runtime/build/host/switch_tests nvn_
if [ "$(uname -s)" = Linux ] && [ -n "${RELIFT_VK_REQUIRE:-}" ]; then
  (cd runtime && sh core/tests/vk-no-icd.sh "$PWD/build/host/switch_vk_tests")
fi
# The desktop host backends against SDL3 and opus: the installed packages, or the pinned release headers.
if pkg-config --exists sdl3 opus 2>/dev/null; then
  make -C runtime ${flipperc[@]+"${flipperc[@]}"} host-check CC=clang
else
  scripts/ci/host-headers.sh "$CI_WORK/host-headers"
  make -C runtime ${flipperc[@]+"${flipperc[@]}"} host-check CC=clang HOST_CHECK_HEADERS="$CI_WORK/host-headers"
fi
if [ "$(uname -s)" = Linux ] && pkg-config --exists sdl3; then
  make -C runtime -j"$jobs" CC=clang test-menu-sdl3
fi
# A player package has no debug server (RL_NO_DEBUG_STUB), and iOS never has one: everything still builds and links.
make -C runtime ${flipperc[@]+"${flipperc[@]}"} -j"$jobs" CC=clang CFLAGS=-DRL_NO_DEBUG_STUB BUILD=build/host-nostub libs all
python3 -I runtime/tools/test_offcpu.py
python3 -I runtime/tools/test_nvn_ab.py
python3 -I runtime/tools/test_win_profdiff.py
python3 -I runtime/tools/test_capture_watch.py
python3 -I runtime/tools/test_libcompare.py
fi
if want pages16 && [ "$(uname -s)" = Linux ]; then
  RELIFT_HOST_PAGE=16384 make -C runtime ${flipperc[@]+"${flipperc[@]}"} ${build[@]+"${build[@]}"} test CC=clang
fi
if want bits36; then
  RELIFT_ADDRESS_BITS=36 make -C runtime ${flipperc[@]+"${flipperc[@]}"} ${build[@]+"${build[@]}"} test CC=clang
fi
if want default && [ "$(uname -s)" = Linux ]; then
  if command -v gdb >/dev/null; then
    make -C runtime ${flipperc[@]+"${flipperc[@]}"} gdb-test CC=clang
  elif [ -n "${CI:-}" ]; then
    echo "error: gdb is missing" >&2
    exit 1
  else
    echo "skipped: gdb frame filter test, no gdb"
  fi
fi