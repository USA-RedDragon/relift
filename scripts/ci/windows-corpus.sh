#!/usr/bin/env bash
# The Windows guest's corpus (guests/windows/guest/corpus): every program is
# built with the pinned zig, lifted with relift, and the lifted images run
# under Wine on a virtual X display; each run's output must equal
# expected/<name>.out and report no call through the safety net. No program
# is skipped: a missing tool fails the job (RELIFT_CI=1), as does a program
# without an expected file.
#
# Vulkan: the corpus's vulkan program loads vulkan-1.dll, which Wine's
# winevulkan forwards to the host Vulkan loader; the loader gets only the
# pinned lavapipe build (scripts/ci/lib.sh, with its patches), so the answer
# does not depend on the runner's own Mesa.
# D3D11: Wine's wined3d on the Mesa llvmpipe OpenGL driver of the Xvfb
# display. The program draws flat colours, so its checksum is the same on
# every rasterizer (recorded on a GPU with wined3d and with DXVK, on
# WARP and on lavapipe).
# Needs: the pinned wine-stable in /opt/wine-stable, Xvfb (xvfb-run), zig, the
# Vulkan loader, the relift binary (RELIFT) and the lavapipe build of
# windows-lavapipe.sh.
# With PART/PARTS (such as 1/4), only the programs dealt to that part, by name
# in order: the lift of each takes about a minute.
# Usage: [RELIFT=path] windows-corpus.sh [PART/PARTS]
. "$(dirname "$0")/lib.sh"

export RELIFT_CI=1
corpus=guests/windows/guest/corpus

# The pinned WineHQ wine-stable (windows-corpus-deps.sh) is not on PATH by default.
export PATH="/opt/wine-stable/bin:$PATH"
[ -n "${XDG_RUNTIME_DIR:-}" ] && [ -d "$XDG_RUNTIME_DIR" ] || {
  export XDG_RUNTIME_DIR="$CI_WORK/xdg"
  mkdir -p "$XDG_RUNTIME_DIR"
  chmod 700 "$XDG_RUNTIME_DIR"
}

if [ -z "${XVFB_INNER:-}" ]; then
  missing=()
  for t in wine xvfb-run Xvfb zig cc; do
    command -v "$t" >/dev/null || missing+=("$t")
  done
  [ ${#missing[@]} -eq 0 ] || { echo "windows-corpus: missing tools: ${missing[*]}" >&2; exit 1; }
  # Every expected file has a program, every program an expected file.
  for src in $(sh "$corpus/programs.sh" "${TARGET:-x86_64-windows-gnu}"); do
    n=$(basename "${src%.*}")
    [ -f "$corpus/expected/$n.out" ] || { echo "windows-corpus: $n has no expected/$n.out" >&2; exit 1; }
  done
  for want in "$corpus"/expected/*.out; do
    n=$(basename "$want" .out)
    [ -f "$corpus/$n.c" ] || [ -f "$corpus/$n.cpp" ] || { echo "windows-corpus: $want has no program" >&2; exit 1; }
  done

  # relift comes from the cross job's artifact (RELIFT), the lavapipe build and
  # the Vulkan headers from windows-lavapipe's: this job only lifts and runs.
  [ -n "${RELIFT:-}" ] || { echo "windows-corpus: RELIFT names no relift binary" >&2; exit 1; }
  chmod +x "$RELIFT"
  [ -x "$RELIFT" ] || { echo "windows-corpus: no relift at $RELIFT" >&2; exit 1; }
  # Built in the cross image, it looks for the C runtime where its source
  # was there (/project/runtime); this checkout's is the same tree.
  RELIFT_RUNTIME_DIR="$ROOT/runtime"
  export RELIFT RELIFT_RUNTIME_DIR
  export VULKAN_HEADERS
  VULKAN_HEADERS=$(vulkan_include_dir)
  icd=$(lavapipe_icd)
  export VK_DRIVER_FILES="$icd" VK_ICD_FILENAMES="$icd"
  export XVFB_INNER=1
  if [ -n "${TMPDIR:-}" ] && [ -z "${RELIFT_TEST_TMP_MOUNT:-}" ]; then
    exec sh "$ROOT/runtime/tools/test-tmp-mount.sh" rw xvfb-run -a -s "-screen 0 1280x1024x24 +extension GLX" "$0" "$@"
  fi
  exec xvfb-run -a -s "-screen 0 1280x1024x24 +extension GLX" "$0" "$@"
fi

export LIFT_FLAGS=${LIFT_FLAGS-}
if [ -n "${1:-}" ]; then
  part=${1%/*} parts=${1#*/}
  names=$(for s in $(sh "$corpus/programs.sh" "${TARGET:-x86_64-windows-gnu}"); do basename "${s%.*}"; done | LC_ALL=C sort)
  PROGRAMS=$(echo "$names" | awk -v p="$part" -v n="$parts" '(NR - 1) % n == p - 1' | tr '\n' ' ')
  [ -n "${PROGRAMS// /}" ] || { echo "windows-corpus: no program in part $1" >&2; exit 1; }
  export PROGRAMS
  echo "part $1: $PROGRAMS"
fi
work="$CI_WORK/windows-corpus"
rm -rf "$work"
mkdir -p "$work"
export WINEPREFIX="$work/prefix" WINEDEBUG=-all WINEDLLOVERRIDES="mscoree,mshtml=" LIBGL_ALWAYS_SOFTWARE=1
wine --version
timeout 120 wineboot --init
sh "$corpus/check.sh" "$work/run"
