#!/usr/bin/env bash
# Assemble one component release in a clean tag checkout on Linux. No publishing.
#   release-components.sh cli-version TAG       prints the validated version for CLI builds
#   release-components.sh cli TAG DIR           DIR already holds the six relift-* executables
#   release-components.sh runtime TAG DIR       writes DIR/runtime-<guest>[-<target>].tar.zst (guest is in TAG)
#   release-components.sh runtime-wasm TAG DIR  adds DIR/runtime-<guest>-wasm32.tar.zst: the runtime precompiled
#                                               for the browser (Linux library is header-only;
#                                               GB/GBA/N64/NDS/SMS need Zig, GB also needs the wasm32-wasip1 Rust target)
# Both write DIR/manifest.json (every asset's size and sha256, the ABI) and
# DIR/SHA256SUMS, then check them against the files.
set -euo pipefail
usage='usage: release-components.sh cli-version TAG | cli|runtime TAG OUTPUT-DIRECTORY | runtime-wasm TAG OUTPUT-DIRECTORY [--n64-transfer-pak]'
mode=${1:?"$usage"}
tag=${2:?"$usage"}
root=$(cd "$(dirname "$0")/../.." && pwd)
# Validate before compiling or packaging, using the manifest's tag grammar.
if [[ $mode == cli-version || $mode == cli ]]; then
  version=$(python3 -IB - "$root/scripts/ci/release_manifest.py" "$tag" <<'PY'
import runpy, sys
match = runpy.run_path(sys.argv[1])["CLI_TAG"].fullmatch(sys.argv[2])
if not match:
    sys.exit(f"invalid cli-v release tag: {sys.argv[2]!r}")
print(match[1])
PY
  )
  if [[ $mode == cli-version ]]; then
    printf '%s\n' "$version"
    exit 0
  fi
fi
out=${3:?"$usage"}
n64_transfer_pak=0
if [[ ${4:-} == --n64-transfer-pak ]]; then
  [[ $# == 4 && $mode == runtime-wasm && $tag == runtime-n64-v* ]] || {
    echo '--n64-transfer-pak requires an N64 runtime-wasm release' >&2
    exit 2
  }
  n64_transfer_pak=1
elif [[ $mode == runtime-wasm ]] && (( $# > 3 )); then
  echo "$usage" >&2
  exit 2
fi
abi_header=$root/runtime/core/include/relift/abi_core.h
# Every asset lists GitHub's address first; MIRROR_BASE (an https address, set once a mirror
# exists) adds the mirror's address second.
base=${GITHUB_SERVER_URL:-https://github.com}/${GITHUB_REPOSITORY:-USA-RedDragon/relift}/releases/download
mirror=(); if [ -n "${MIRROR_BASE:-}" ]; then mirror=(--mirror-base "$MIRROR_BASE"); fi
manifest() { python3 -I "$root/scripts/ci/release_manifest.py" --tag "$tag" --dir "$out" --abi-header "$abi_header" --github-base "$base" "${mirror[@]}" "$@"; }

rust_host() {
  local host
  host=$(rustc -vV | sed -n 's/^host: //p') || return
  [[ -n $host ]] || { echo 'rustc did not report its host triple' >&2; return 1; }
  printf '%s\n' "$host"
}

check_gb_symbols() {
  local nm=${LLVM_NM:-}
  if [[ -z $nm ]]; then
    local host
    host=$(rust_host)
    nm=$(rustc --print sysroot)/lib/rustlib/$host/bin/llvm-nm
    [[ -x $nm ]] || nm=llvm-nm
  fi
  python3 -I "$root/scripts/ci/check_gb_device_symbols.py" "$nm" "$1"
}

case $mode in
  cli)
    for host in linux-x64 linux-arm64 windows-x64 windows-arm64 macos-x64 macos-arm64; do
      exe=relift-$host
      if [[ $host == windows-* ]]; then exe+=.exe; fi
      test -s "$out/$exe" || { echo "missing $exe" >&2; exit 1; }
    done
    python3 -IB "$root/scripts/ci/rust_notices.py" "$out/relift-cli-LICENSE.txt"
    manifest --require-all-hosts
    ;;
  runtime)
    [[ $tag =~ ^runtime-([a-z0-9]+)-v ]] || { echo "a runtime release needs a runtime-<guest>-v tag, got $tag" >&2; exit 1; }
    guest=${BASH_REMATCH[1]}
    # Each GB archive serves one target. Stage its library separately
    # from tracked sources so an old checkout build can never leak in.
    paths=(LICENSE runtime/assets runtime/core runtime/cpus runtime/gpuapi
           runtime/host runtime/third_party "runtime/guests/$guest")
    targets=(linux-x64 linux-arm64 windows-x64 windows-arm64 macos-x64 macos-arm64)
    case $guest in
      gb|n64) paths+=(guests/gb/devices) ;;
      switch|linux|macos|windows)
        # The translator and runtime code libraries inherit workspace manifests.
        paths+=(Cargo.toml Cargo.lock rust-toolchain.toml core cpus gpus guests relift testguest)
        ;;
      sms) paths+=(runtime/guests/genesis/mdpad.h runtime/guests/genesis/mdpins.h runtime/guests/genesis/run/ports_gen.c) ;;
      gba|nds|supervision) ;;
      gc)
        paths+=(Cargo.toml Cargo.lock rust-toolchain.toml core cpus gpus guests relift testguest runtime/Makefile)
        ;;
      *) echo "unknown guest $guest" >&2; exit 1 ;;
    esac
    case $guest in
      gb|gba|nds|n64|sms|supervision|switch) targets+=(android-arm64 android-x64 ios-arm64 ios-sim-arm64) ;;
    esac
    test -d "$root/runtime/guests/$guest" || { echo "no runtime/guests/$guest" >&2; exit 1; }
    mkdir -p "$out"
    out=$(realpath "$out")
    list=$(mktemp -p "${RUNNER_TEMP:-$out}")
    pack_runtime() {
      local archive=$1
      shift
      (cd "$root" && git ls-files -z -- "${paths[@]}" ':!runtime/**/tests/**' ':!runtime/**/devtests/**' |
        tar --null --no-recursion --files-from=- "$@" --format=pax --pax-option=delete=atime,delete=ctime,exthdr.name=%d/PaxHeaders/%f --mtime=@0 --owner=0 --group=0 -cf - |
        zstd -q -T2 -3 -o "$archive")
      tar --zstd -tf "$archive" > "$list"
      grep -Fxq runtime/core/core.h "$list"
      grep -q "^runtime/guests/$guest/" "$list"
    }
    if [[ $guest == gb || $guest == n64 ]]; then
      stage=$(mktemp -d -p "${RUNNER_TEMP:-$out}")
      stage=$(realpath "$stage")
      trap 'rm -rf -- "$stage"' EXIT
      bash "$root/scripts/stage-runtime-notices.sh" "$stage/base"
      # A local rehearsal may request just one target. Releases cover all.
      if [[ -n ${4:-} ]]; then targets=("$4"); fi
      for t in "${targets[@]}"; do
        case $t in
          linux-x64) triple=x86_64-unknown-linux-gnu ;;
          linux-arm64) triple=aarch64-unknown-linux-gnu ;;
          windows-x64) triple=x86_64-pc-windows-gnullvm ;;
          windows-arm64) triple=aarch64-pc-windows-gnullvm ;;
          macos-x64) triple=x86_64-apple-darwin ;;
          macos-arm64) triple=aarch64-apple-darwin ;;
          android-arm64) triple=aarch64-linux-android ;;
          android-x64) triple=x86_64-linux-android ;;
          ios-arm64) triple=aarch64-apple-ios ;;
          ios-sim-arm64) triple=aarch64-apple-ios-sim ;;
          *) echo "unknown GB target $t" >&2; exit 1 ;;
        esac
        case $triple in x86_64-*) cpu=x86-64 ;; aarch64-*) cpu=generic ;; esac
        CARGO_ENCODED_RUSTFLAGS=-Ctarget-cpu=$cpu CARGO_TARGET_DIR=$stage/build \
          cargo build --release --locked --quiet --no-default-features --target "$triple" \
          --manifest-path "$root/guests/gb/devices/Cargo.toml"
        lib=librelift_gb_devices.a
        check_gb_symbols "$stage/build/$triple/release/$lib"
        install -Dm644 "$stage/build/$triple/release/$lib" "$stage/runtime/lib/$triple/$lib"
        cp "$stage/base/runtime-NOTICES" "$stage/runtime/lib/runtime-NOTICES"
        python3 -IB "$root/scripts/ci/gb-device-notices.py" "$triple" \
          "$stage/runtime/lib/runtime-NOTICES" "$stage/runtime/lib/$triple/$lib"
        pack_runtime "$out/runtime-$guest-$t.tar.zst" -C "$stage" \
          "runtime/lib/$triple/$lib" runtime/lib/runtime-NOTICES
      done
    elif [[ $guest == supervision ]]; then
      stage=$(mktemp -d -p "${RUNNER_TEMP:-$out}")
      stage=$(realpath "$stage")
      trap 'rm -rf -- "$stage"' EXIT
      bash "$root/scripts/stage-runtime-notices.sh" "$stage/runtime/licenses"
      test -s "$stage/runtime/licenses/runtime-NOTICES"
      pack_runtime "$out/runtime-$guest.tar.zst" -C "$stage" --sort=name --recursion runtime/licenses
    else
      pack_runtime "$out/runtime-$guest.tar.zst"
    fi
    rm -f "$list"
    args=(); for t in "${targets[@]}"; do args+=(--target "$t"); done
    manifest "${args[@]}"
    ;;
  runtime-wasm)
    [[ $tag =~ ^runtime-([a-z0-9]+)-v ]] || { echo "a runtime release needs a runtime-<guest>-v tag, got $tag" >&2; exit 1; }
    guest=${BASH_REMATCH[1]}
    pack_guest=$guest
    test -s "$out/manifest.json" || { echo "run the runtime mode first" >&2; exit 1; }
    case $guest:$n64_transfer_pak in
      gb:0|n64:1)
        target=$(mktemp -d -p "${RUNNER_TEMP:-$out}")
        trap 'rm -rf -- "$target"' EXIT
        # Panic locations survive stripping. Remap dependencies too, not just the final crate.
        # Cargo's encoded form keeps each prefix intact even when it contains spaces.
        if [[ -v CARGO_ENCODED_RUSTFLAGS ]]; then
          flags=$CARGO_ENCODED_RUSTFLAGS
        else
          # Like native-release.sh, split only on ASCII spaces. Command
          # substitution would strip trailing newlines from the last flag.
          IFS=' ' read -r -d '' -a plain < <(printf '%s\0' "${RUSTFLAGS-}")
          flags=
          for arg in "${plain[@]}"; do
            flags+="${flags:+$'\x1f'}$arg"
          done
        fi
        cargo_home=$(realpath -m "${CARGO_HOME:-$HOME/.cargo}")
        target=$(realpath "$target")
        for map in "$(realpath "$root")=/relift/src" "$cargo_home=/relift/cargo" "$target=/relift/target"; do
          flags+="${flags:+$'\x1f'}--remap-path-prefix=$map"
        done
        flags+="${flags:+$'\x1f'}-Ctarget-cpu=generic"
        CARGO_HOME=$cargo_home CARGO_ENCODED_RUSTFLAGS=$flags CARGO_TARGET_DIR=$target \
          cargo build --release --locked --quiet --no-default-features --target wasm32-wasip1 \
          --manifest-path "$root/guests/gb/devices/Cargo.toml"
        devices=$target/wasm32-wasip1/release/librelift_gb_devices.a
        strip=${LLVM_STRIP:-}
        if [[ -z $strip ]]; then
          host=$(rust_host)
          strip=$(rustc --print sysroot)/lib/rustlib/$host/bin/llvm-strip
        fi
        check_gb_symbols "$devices"
        "$strip" --strip-debug --remove-section=.llvmbc --remove-section=.llvmcmd "$devices"
        python3 -I "$root/scripts/ci/check_wasm_archive.py" "$devices"
        ;;
      gba:0|n64:0|nds:0|sms:0|supervision:0) devices=- ;;
      linux:0) pack_guest=library; devices=- ;;
      *) echo "no wasm32 runtime pack for $guest yet" >&2; exit 1 ;;
    esac
    python3 -I "$root/scripts/ci/wasm-runtime-pack.py" "$pack_guest" "$root/runtime" \
      "$devices" "$out" "${tag#*-v}"
    if [[ $devices != - ]]; then rm -rf -- "$target"; trap - EXIT; fi
    rm -rf "$out/relift-runtime-$pack_guest-wasm32"
    mv "$out/relift-runtime-$pack_guest-wasm32.tar.zst" "$out/runtime-$guest-wasm32.tar.zst"
    # Run after `runtime`: the manifest is written again with the same targets plus this asset.
    args=(); for t in $(python3 -I -c 'import json,sys; print(*json.load(open(sys.argv[1]))["targets"])' "$out/manifest.json"); do args+=(--target "$t"); done
    manifest "${args[@]}"
    ;;
  *) echo "$usage" >&2; exit 2 ;;
esac
cd "$out"
sha256sum --check --quiet SHA256SUMS
