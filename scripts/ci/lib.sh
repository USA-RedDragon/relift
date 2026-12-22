# Shared by every scripts/ci job. Sourced, not run.
set -euo pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
cd "$ROOT"

CI_WORK=${CI_WORK:-${RUNNER_TEMP:-${XDG_CACHE_HOME:-$HOME/.cache}/relift-ci}}
mkdir -p "$CI_WORK"
export RELIFT_REPORT_DIR=${RELIFT_REPORT_DIR:-$CI_WORK/reports}

# The docker run options that keep a container on the cores all.sh gave the
# job (CI_CPUSET); empty when the job has the whole host.
DOCKER_CPUS=()
[ -z "${CI_CPUSET:-}" ] || DOCKER_CPUS=(--cpuset-cpus "$CI_CPUSET")

# meta_jq FILTER...: `cargo metadata` through jq, one line per result. It fails (so a
# script under set -e stops) when cargo or jq fails, as a jq that cannot load does, and
# when the list is empty: a process substitution hides both, and an empty test list
# meant "run everything".
meta_jq() {
  local out
  out=$(cargo metadata --no-deps --format-version 1 --locked | jq -r "$@") || {
    echo "meta_jq: cargo metadata or jq failed" >&2
    return 1
  }
  [ -n "$out" ] || { echo "meta_jq: an empty list from: $*" >&2; return 1; }
  printf '%s\n' "$out"
}

# zig_shims DIR ZIG: ld.lld and llvm-objcopy in DIR, each running the pinned zig's own
# (`zig ld.lld`, `zig objcopy`). The macOS jobs (all.sh puts DIR on the Mac's PATH, a hosted
# runner gets it from install-zig.sh) call both by name, and zig ships neither as a command.
zig_shims() {
  local dir=$1 zig=$2
  mkdir -p "$dir"
  printf '#!/bin/sh\nexec "%s" ld.lld "$@"\n' "$zig" >"$dir/ld.lld"
  printf '#!/bin/sh\nexec "%s" objcopy "$@"\n' "$zig" >"$dir/llvm-objcopy"
  chmod +x "$dir/ld.lld" "$dir/llvm-objcopy"
}

ACTIONLINT_VERSION=1.7.12
ACTIONLINT_SHA256=8aca8db96f1b94770f1b0d72b6dddcb1ebb8123cb3712530b08cc387b349a3d8
CARGO_DENY_VERSION=0.20.2
CARGO_DENY_SHA256=9f12ed4c49936e09b48bf862b595cde2fe64fcbd9d74dfacac6131ca824c8d5f
PANDOC_VERSION=3.13
PANDOC_SHA256=38aa33b325a2bc96a4c39409631212db55702f564250bcdbead180b3bf646389
APPIMAGETOOL_VERSION=1.9.1
APPIMAGETOOL_SHA256=ed4ce84f0d9caff66f50bcca6ff6f35aae54ce8135408b3fa33abfc3cb384eb0
SPIRV_TOOLS_VERSION=2026.4
SPIRV_TOOLS_SHA256=92df4c377603f086c3d2a1eb2bd9b8f883a73ca890fb939d78a0cecdcc01686c
# The SPIRV-Headers commit SPIRV-Tools pins in its DEPS file for that release.
SPIRV_HEADERS_COMMIT=496543121ce6419f23d6fa5d7194ba66c36212d2
SPIRV_HEADERS_SHA256=a9bb9c48713245eacf97cc539b6f1d45405a92d8813f8b82e635f0a085ee9898
ZIG_VERSION=0.17.1
ZIG_SHA256=3581863e3cbcfd0fce0efc682ce7e9e93da96668a977791d356a26d2a7e9b17a
ZIG_SHA256_AARCH64_MACOS=75f1bc7a1e9852f17ec9a0c1895f767c4ec56d46bc8a834920eece1d0359dd8d
# WineHQ's wine-stable for the Windows corpus (its apt repository keeps old versions).
WINEHQ_VERSION=11.0.0.0~noble-1
WINEHQ_KEY_SHA256=d965d646defe94b3dfba6d5b4406900ac6c81065428bf9d9303ad7a72ee8d1b8
# wgpu-native's release archive (libwgpu_native.a) for the WebAssembly host's GPU test; it must match
# runtime/third_party/wgpu-native/RELIFT.md.
WGPU_NATIVE_VERSION=29.0.1.1
WGPU_NATIVE_SHA256_LINUX_X86_64=95a4d90c071005a98d03eab348beaa6b07e16eb00d1dcdb9f8348f75eb97ec5a
VULKAN_HEADERS_VERSION=1.4.363
VULKAN_HEADERS_SHA256=cbaf687d3c59b9666fe080e7f8396b6b4f4d344a768ee6b337c59852f4526b68

# ci_apt_sources [ETC_APT [OUT]]: fill APT_SOURCE_OPTS with the apt options that make
# apt read only the sources relift uses: Ubuntu's own (ubuntu.sources, or
# ubuntu.list on older images) and the one repository relift adds itself
# (winehq.list, written by windows-corpus-deps.sh). The hosted runner image
# also ships third-party lists (Microsoft's packages repository, for one) that
# relift never installs from; their outage must not fail an apt update. The
# runner's own files are left alone: the wanted ones are copied into OUT
# (default $CI_WORK/apt-sources) and apt is pointed there, with the main
# sources.list replaced by an empty one.
CI_APT_SOURCE_FILES=(ubuntu.sources ubuntu.list winehq.list)
APT_SOURCE_OPTS=()
ci_apt_sources() {
  local etc=${1:-/etc/apt} out=${2:-$CI_WORK/apt-sources} f
  rm -rf "$out"
  mkdir -p "$out/sources.list.d"
  : >"$out/sources.list"
  for f in "${CI_APT_SOURCE_FILES[@]}"; do
    [ ! -f "$etc/sources.list.d/$f" ] || cp "$etc/sources.list.d/$f" "$out/sources.list.d/$f"
  done
  APT_SOURCE_OPTS=(-o "Dir::Etc::sourcelist=$out/sources.list" -o "Dir::Etc::sourceparts=$out/sources.list.d")
}

ci_sha256_matches() {
  local sum=$1 file=$2 digest
  [ -f "$file" ] || return 1
  if command -v sha256sum >/dev/null; then
    digest=$(sha256sum <"$file") || return 1
  else
    digest=$(shasum -a 256 <"$file") || return 1
  fi
  [ "${digest%% *}" = "$sum" ]
}

# fetch URL SHA256 OUT [MAX_SECONDS [RETRIES]]: download once into the work dir and check the hash.
# When CI_MIRROR_BASE (an https address of our own mirror) is set, the same bytes are also tried
# at $CI_MIRROR_BASE/<sha256> after URL fails: files there are named by their hash, so a
# mirror can never hand out different bytes than the pin.
fetch() {
  local url=$1 sum=$2 out=$3 src part
  if ! ci_sha256_matches "$sum" "$out"; then
    mkdir -p "$(dirname "$out")" || return 1
    local sources=("$url")
    if [ -n "${CI_MIRROR_BASE:-}" ]; then sources+=("${CI_MIRROR_BASE%/}/$sum"); fi
    for src in "${sources[@]}"; do
      part=$(mktemp "$out.part.XXXXXXXX") || return 1
      # Callers trying mirrors use fetch in an if, which disables errexit
      # throughout the function. Never publish a partial or unverified file.
      if curl -fsSL --connect-timeout 20 --max-time "${4:-180}" --speed-limit 200000 --speed-time 20 \
        --retry "${5:-3}" --retry-all-errors -o "$part" "$src" &&
        ci_sha256_matches "$sum" "$part"; then
        if mv "$part" "$out"; then return 0; fi
        rm -f "$part"
        return 1
      fi
      rm -f "$part"
      echo "fetch: $src failed or did not match its pinned sha256" >&2
    done
    return 1
  fi
}

# wgpu_native_lib: unpack the pinned wgpu-native release once into the work dir
# and print the path of its static library (Linux x86-64).
wgpu_native_lib() {
  local dir="$CI_WORK/wgpu-native-$WGPU_NATIVE_VERSION"
  if [ ! -f "$dir/lib/libwgpu_native.a" ]; then
    fetch "https://github.com/gfx-rs/wgpu-native/releases/download/v$WGPU_NATIVE_VERSION/wgpu-linux-x86_64-release.zip" \
      "$WGPU_NATIVE_SHA256_LINUX_X86_64" "$dir.zip" >&2
    rm -rf "$dir"
    mkdir -p "$dir"
    python3 -I -c 'import sys, zipfile; zipfile.ZipFile(sys.argv[1]).extractall(sys.argv[2])' "$dir.zip" "$dir"
  fi
  echo "$dir/lib/libwgpu_native.a"
}

# fetch_any SHA256 OUT URL...: the same pinned bytes from the first of several sources that
# serves them.
fetch_any() {
  local sum=$1 out=$2 url
  shift 2
  for url in "$@"; do
    if fetch "$url" "$sum" "$out"; then return 0; fi
  done
  return 1
}

# vulkan_include_dir: unpack the pinned Vulkan-Headers once into the work dir
# and print its include directory, so the known-answer programs do not depend
# on the distribution's headers.
vulkan_include_dir() {
  local dir="$CI_WORK/vulkan-headers-$VULKAN_HEADERS_VERSION"
  if [ ! -f "$dir/include/vulkan/vulkan.h" ]; then
    fetch "https://github.com/KhronosGroup/Vulkan-Headers/archive/refs/tags/v$VULKAN_HEADERS_VERSION.tar.gz" \
      "$VULKAN_HEADERS_SHA256" "$dir.tgz" >&2
    rm -rf "$dir"
    mkdir -p "$dir"
    tar -xzf "$dir.tgz" -C "$dir" --strip-components=1
  fi
  echo "$dir/include"
}

# spirv_val_dir: build the pinned spirv-val once into the work dir and
# print the directory that holds it.
spirv_val_dir() {
  local dir="$CI_WORK/spirv-tools-$SPIRV_TOOLS_VERSION"
  if [ ! -x "$dir/build/tools/spirv-val" ]; then
    fetch "https://github.com/KhronosGroup/SPIRV-Tools/archive/refs/tags/v$SPIRV_TOOLS_VERSION.tar.gz" \
      "$SPIRV_TOOLS_SHA256" "$dir/tools.tgz" >&2
    fetch "https://github.com/KhronosGroup/SPIRV-Headers/archive/$SPIRV_HEADERS_COMMIT.tar.gz" \
      "$SPIRV_HEADERS_SHA256" "$dir/headers.tgz" >&2
    rm -rf "$dir/src" "$dir/headers" "$dir/build"
    mkdir -p "$dir/src" "$dir/headers"
    tar -xzf "$dir/tools.tgz" -C "$dir/src" --strip-components=1
    tar -xzf "$dir/headers.tgz" -C "$dir/headers" --strip-components=1
    local gen=()
    command -v ninja >/dev/null && gen=(-G Ninja)
    cmake -S "$dir/src" -B "$dir/build" "${gen[@]}" -DCMAKE_BUILD_TYPE=Release \
      -DSPIRV-Headers_SOURCE_DIR="$dir/headers" -DSPIRV_SKIP_TESTS=ON -DSPIRV_WERROR=OFF >/dev/null
    cmake --build "$dir/build" --target spirv-val -j "$(nproc 2>/dev/null || sysctl -n hw.ncpu)" >/dev/null
  fi
  echo "$dir/build/tools"
}

# Lavapipe from a pinned Mesa release, for the GPU translator's known answers.
# Distribution packages lag: before 26.2 lavapipe draws nothing for the
# translated native mesh pipelines. scripts/ci/patches/mesa-*.patch apply on
# top: mesa-lvp-uniform-global-load makes a uniform global load in task and
# mesh code run only when some invocation is active, so a load behind a
# null check no longer reads address 0 on CPUs without AVX-512 (every mesh
# case crashed there, on 26.3.0, 26.3.1 and main 3cab3758c alike).
MESA_VERSION=26.3.1
MESA_SHA256=4e4e438eac7b840a9383988cbb7c08dad8041da544b9319fc26d319fa7348961
# The same tree (diff -r finds no difference) from the Mesa project's GitLab
# tag archive, for when archive.mesa3d.org is unreachable from a runner.
MESA_MIRROR_URL=https://gitlab.freedesktop.org/mesa/mesa/-/archive/mesa-$MESA_VERSION/mesa-mesa-$MESA_VERSION.tar.gz
MESA_MIRROR_SHA256=ff7f7beff953ea5bb5ad4efed7ffe313bfb683a954529e1969e3cc2eef9173ea
MESON_VERSION=1.9.1
MESON_SHA256=f824ab770c041a202f532f69e114c971918ed2daff7ea56583d80642564598d0
MESON_URL=https://files.pythonhosted.org/packages/9c/07/b48592d325cb86682829f05216e4efb2dc881762b8f1bafb48b57442307a/meson-$MESON_VERSION-py3-none-any.whl

# lavapipe_dir: the work dir folder of the pinned, patched lavapipe build.
lavapipe_dir() {
  echo "$CI_WORK/lavapipe-$MESA_SHA256-$(cat "$ROOT"/scripts/ci/patches/mesa-*.patch | sha256sum | cut -c1-16)"
}

# lavapipe_icd: build lavapipe once into the work dir and print its ICD
# manifest. Needs LLVM, ninja, bison, flex, glslang, python3 with mako and
# pyyaml, and the zlib, expat and zstd headers.
lavapipe_icd() {
  local dir
  dir=$(lavapipe_dir)
  if [ ! -f "$dir/lvp_icd.json" ]; then
    # Callers run this inside $(...), where errexit is off: stop on a failed
    # download instead of extracting a file that is not there. One try per
    # host, so a dead host costs seconds, not the retries of fetch.
    fetch "https://archive.mesa3d.org/mesa-$MESA_VERSION.tar.xz" "$MESA_SHA256" "$dir/mesa.tar" 60 1 >&2 ||
      fetch "$MESA_MIRROR_URL" "$MESA_MIRROR_SHA256" "$dir/mesa.tar" 120 2 >&2 || return 1
    fetch "$MESON_URL" "$MESON_SHA256" "$dir/meson.whl" >&2 || return 1
    rm -rf "$dir/src" "$dir/build" "$dir/lib"
    mkdir -p "$dir/src" "$dir/lib"
    tar -xf "$dir/mesa.tar" -C "$dir/src" --strip-components=1 || return 1
    local pf
    for pf in "$ROOT"/scripts/ci/patches/mesa-*.patch; do
      patch -d "$dir/src" -p1 --quiet <"$pf" || return 1
    done
    printf '#!/usr/bin/env python3\nimport sys\nsys.path.insert(0, "%s")\nfrom mesonbuild.mesonmain import main\nsys.exit(main())\n' \
      "$dir/meson.whl" >"$dir/meson"
    chmod +x "$dir/meson"
    if ! (
      "$dir/meson" setup "$dir/build" "$dir/src" --buildtype=release -Dgallium-drivers=llvmpipe -Dvulkan-drivers=swrast \
        -Dplatforms= -Dglx=disabled -Degl=disabled -Dgles1=disabled -Dgles2=disabled -Dopengl=false -Dgbm=disabled \
        -Dllvm=enabled -Dshared-llvm=enabled -Dvideo-codecs= -Dtools= -Dbuild-tests=false -Dvulkan-layers= &&
        ninja -C "$dir/build" src/gallium/targets/lavapipe/libvulkan_lvp.so
    ) >"$dir/build.log" 2>&1; then
      tail -n 40 "$dir/build.log" >&2
      return 1
    fi
    cp "$dir/build/src/gallium/targets/lavapipe/libvulkan_lvp.so" "$dir/lib/"
    rm -rf "$dir/src" "$dir/build" "$dir/build.log"
    printf '{"file_format_version": "1.0.1", "ICD": {"library_path": "%s", "api_version": "1.4.0"}}\n' \
      "$dir/lib/libvulkan_lvp.so" >"$dir/lvp_icd.json"
  fi
  echo "$dir/lvp_icd.json"
}

# ci_tree_fresh: on a GitHub runner, a restored target dir (rust-cache with
# cache-workspace-crates, or the macOS release crates) is used as it is: a
# fresh checkout gives every source file the time of the checkout, newer than
# every cached build, so cargo would rebuild every workspace crate and all
# that depend on them (the generated x86 templates among them, minutes on a
# cold runner). The target dir keeps a record of the tracked files (`git
# ls-files -s`) whose content its builds come from; each tracked file whose
# content matches the record gets an old time, so cargo takes the cached
# build as current, and any other file keeps the checkout's time and rebuilds
# what depends on it. While a job runs the record holds only the matching
# files. The outermost scripts/ci script of the job records the whole tree
# only when it ends with status 0 after a cargo build, test, check or run of
# its own (or of a script it ran) succeeded: a failed or cancelled job, whose
# cache is still saved, a helper script that builds nothing, and a workflow
# step that only sources this file never vouch for files they did not build.
# Never on a developer's tree, where an edit must rebuild.
ci_tree_fresh() {
  [ "${GITHUB_ACTIONS:-}" = true ] && [ -z "${CI_TREE_FRESH:-}" ] && git -C "$ROOT" rev-parse --git-dir >/dev/null 2>&1 || return 0
  local target=${CARGO_TARGET_DIR:-$ROOT/target}
  mkdir -p "$target"
  CI_TREE_RECORD="$target/.tree-files-2"
  git -c core.quotepath=off ls-files -s >"$CI_TREE_RECORD.now"
  if [ -f "$CI_TREE_RECORD" ]; then
    awk -F'\t' 'NR == FNR { old[$0] = 1; next } $0 in old' "$CI_TREE_RECORD" "$CI_TREE_RECORD.now" >"$CI_TREE_RECORD.keep"
    cut -f2- "$CI_TREE_RECORD.keep" | tr '\n' '\0' | xargs -0 touch -h -t 200001010000 2>/dev/null || true
    mv "$CI_TREE_RECORD.keep" "$CI_TREE_RECORD"
  else
    : >"$CI_TREE_RECORD"
  fi
  rm -f "$CI_TREE_RECORD.built"
  echo "ci_tree_fresh: $(wc -l <"$CI_TREE_RECORD" | tr -d ' ') of $(wc -l <"$CI_TREE_RECORD.now" | tr -d ' ') tracked files match the cached builds" >&2
  case ${BASH_SOURCE[${#BASH_SOURCE[@]} - 1]} in
    */lib.sh | lib.sh) ;;
    "$ROOT"/scripts/ci/*.sh | scripts/ci/*.sh)
      export CI_TREE_FRESH=1 CI_TREE_RECORD
      trap 'ci_tree_record $?' EXIT
      ;;
  esac
}
# ci_tree_record STATUS: after a successful job that built, the record keeps
# the files that already matched and adds each changed file that no build
# left over from before the job reads (by the target dir's dep-info files).
# A changed file such a build reads keeps its new time next run, so that
# build is redone then.
# ci_skips_print: the tests that could not run in this job (relift_build::
# skip_test writes them to RELIFT_SKIP_LOG), printed where the job log shows
# them; cargo test hides a passing test's own output.
ci_skips_print() {
  [ -n "${RELIFT_SKIP_LOG:-}" ] && [ -s "$RELIFT_SKIP_LOG" ] || return 0
  echo "::group::tests that could not run here ($(wc -l <"$RELIFT_SKIP_LOG" | tr -d ' '))"
  sort "$RELIFT_SKIP_LOG" | uniq -c
  echo "::endgroup::"
}
ci_tree_record() {
  ci_skips_print
  if [ "$1" -eq 0 ] && [ -f "$CI_TREE_RECORD.built" ]; then
    local target=${CI_TREE_RECORD%/*}
    # The sources of every build this job did not redo (its dep-info file
    # is older than the job): a changed file one of them reads is stale there.
    find "$target" -maxdepth 5 -path '*/deps/*.d' -type f ! -newer "$CI_TREE_RECORD.now" -print0 2>/dev/null |
      xargs -0 cat 2>/dev/null |
      awk -v root="$ROOT/" '
        /^[^#].*: / { sub(/^[^:]*: /, ""); gsub(/\\ /, "\001"); n = split($0, f, " ")
          for (i = 1; i <= n; i++) { p = f[i]; gsub("\001", " ", p); if (index(p, root) == 1) print substr(p, length(root) + 1) } }
      ' | LC_ALL=C sort -u >"$CI_TREE_RECORD.stale"
    awk -F'\t' '
      FILENAME == ARGV[1] { stale[$0] = 1; next }
      FILENAME == ARGV[2] { keep[$0] = 1; print; next }
      !($0 in keep) && !($2 in stale) { print }
    ' "$CI_TREE_RECORD.stale" "$CI_TREE_RECORD" "$CI_TREE_RECORD.now" >"$CI_TREE_RECORD.new"
    rm -f "$CI_TREE_RECORD.stale"
    mv "$CI_TREE_RECORD.new" "$CI_TREE_RECORD"
  fi
  rm -f "$CI_TREE_RECORD.built" "$CI_TREE_RECORD.now"
}
# ci_no_zero_tests FILE: fails when a test binary in the captured cargo test
# output ran 0 tests (a filter that matched nothing, an empty target, a
# renamed test). A crate with no doc tests sets doctest = false and a target
# with no tests test = false, so cargo never starts an empty harness.
ci_no_zero_tests() {
  # A test may execute another test binary deliberately. Its inherited output
  # is not a cargo-started harness (diff's replaced-executable test does this
  # on multicall hosts). Only inspect the first count after each cargo header.
  # Before any recognized header, quiet logs retain the conservative check.
  awk '
    { gsub(/\033\[[0-9;]*m/, ""); sub(/\r$/, "") }
    /^[[:space:]]*Running .+ \(.+\)$/ || /^[[:space:]]*Doc-tests / {
      header = $0; headers = 1; count = 1; next
    }
    /^running [0-9]+ tests?$/ {
      if ((count || !headers) && $2 == 0) {
        print "ci: a test binary ran 0 tests:"
        if (header != "") print header
        print $0
        bad = 1
      }
      count = 0
    }
    END { exit bad }
  ' "$1" >&2
}
# cargo: marks a successful build, test, check or run for ci_tree_record. A
# cargo test that runs any test binary with 0 tests fails (ci_no_zero_tests);
# --no-run and --list run none, and CI_ALLOW_ZERO_TESTS=1 turns the check off.
cargo() {
  local a sub= check=
  for a in "$@"; do
    case $a in
      --) break ;;
      +* | -*) ;;
      *) [ -n "$sub" ] || sub=$a ;;
    esac
  done
  case $sub in test | t) check=1 ;; esac
  for a in "$@"; do
    case $a in --no-run | --list) check= ;; esac
  done
  [ -z "${CI_ALLOW_ZERO_TESTS:-}" ] || check=
  if [ -n "$check" ]; then
    local out rc
    out=$(mktemp "${TMPDIR:-/tmp}/ci-cargo-test.XXXXXX")
    command cargo "$@" 2>&1 | tee "$out"
    rc=${PIPESTATUS[0]}
    [ "$rc" -ne 0 ] || ci_no_zero_tests "$out" || rc=1
    rm -f "$out"
    [ "$rc" -eq 0 ] || return "$rc"
  else
    command cargo "$@" || return
  fi
  [ -n "${CI_TREE_RECORD:-}" ] || return 0
  for a in "$@"; do
    case $a in
      +* | -*) ;;
      build | b | test | t | check | c | clippy | run | r | rustc | doc | d | bench)
        touch "$CI_TREE_RECORD.built"
        return 0
        ;;
      *) return 0 ;;
    esac
  done
}
ci_tree_fresh
