#!/usr/bin/env bash
# Build the C runtime and run its tests with the default layout, simulated
# 16 KiB host pages (Linux), the 36-bit layout, and the gdb frame filter when
# gdb is present.
. "$(dirname "$0")/lib.sh"

jobs=${CI_JOBS:-2}
make -C runtime -j"$jobs" CC=clang
make -C runtime test CC=clang
# The desktop host backends against SDL3 and opus: the installed packages, or the pinned release headers.
if pkg-config --exists sdl3 opus 2>/dev/null; then
  make -C runtime host-check CC=clang
else
  scripts/ci/host-headers.sh "$CI_WORK/host-headers"
  make -C runtime host-check CC=clang HOST_CHECK_HEADERS="$CI_WORK/host-headers"
fi
# A player package has no debug server (RL_NO_DEBUG_STUB), and iOS never has one: everything still builds and links.
make -C runtime -j"$jobs" CC=clang CFLAGS=-DRL_NO_DEBUG_STUB BUILD=build/host-nostub libs all
python3 -I runtime/tools/test_offcpu.py
python3 -I runtime/tools/test_win_profdiff.py
if [ "$(uname -s)" = Linux ]; then
  RELIFT_HOST_PAGE=16384 make -C runtime test CC=clang
fi
RELIFT_ADDRESS_BITS=36 make -C runtime test CC=clang
if [ "$(uname -s)" = Linux ]; then
  if command -v gdb >/dev/null; then
    make -C runtime gdb-test CC=clang
  elif [ -n "${CI:-}" ]; then
    echo "error: gdb is missing" >&2
    exit 1
  else
    echo "skipped: gdb frame filter test, no gdb"
  fi
fi
