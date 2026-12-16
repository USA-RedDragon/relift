#!/usr/bin/env bash
# glx_check.sh on a host whose Xvfb does not start (not installed, or it dies)
# must stop with a message naming Xvfb, not run the GLX programs against a
# display that is not there (the native i386 oracle once crashed in libX11's
# XDefaultScreen on the NULL Display XOpenDisplay returned).
# The Xvfb here is a stub that exits at once; the compile steps and the Mesa
# vendor file are the real ones, so a host without them skips with a note.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
. "$root/scripts/ci/lib.sh"
# Lint-only runners do not install the i386 build toolchain. The dead-Xvfb
# regression can reach the display check only when its real compilers exist.
if ! command -v "${ZIG:-zig}" >/dev/null 2>&1; then
  echo "glx-check-test: skipped: no zig compiler"
  exit 0
fi
work=$(mktemp -d "${CI_WORK:-${TMPDIR:-$HOME/.cache}}/glx-check-test.XXXXXX") || exit 1
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/bin"
printf '#!/bin/sh\nexit 1\n' > "$work/bin/Xvfb"
chmod +x "$work/bin/Xvfb"
status=0
PATH="$work/bin:$PATH" bash "$root/runtime/gpuapi/i386/tests/glx_check.sh" "$work/out" > "$work/log" 2>&1 || status=$?
if grep -q 'no Mesa EGL vendor file' "$work/log" || [ ! -d /usr/lib32 ]; then
  echo "glx-check-test: skipped: no Mesa EGL vendor file or no /usr/lib32 on this host"
  exit 0
fi
if [ "$status" -eq 0 ] || [ "$status" -ge 128 ]; then
  echo "glx-check-test: glx_check.sh exited $status with a dead Xvfb; want a plain failure" >&2
  cat "$work/log" >&2
  exit 1
fi
grep -q 'Xvfb' "$work/log" || {
  echo "glx-check-test: the failure does not name Xvfb" >&2
  cat "$work/log" >&2
  exit 1
}
echo "glx-check-test: ok"
