#!/usr/bin/env bash
# The relift crate's end-to-end test targets (every tests/e2e*.rs). With the
# argument slow, gb, n64, linux, mods or tools, only the targets listed below
# for it; with rest, every other one, so a new target lands in exactly one
# part; with none, all of them. linux is the Linux corpus, whose dynamic
# program lifts and compiles glibc: about four minutes cold, too much to add
# to rest; mods builds a Switch program with bundled mods several times, about
# four minutes on a hosted runner; gb builds seven Game Boy cartridges, about
# eight minutes of a hosted runner's CPU, so gb-1 and gb-2 each run half of
# its tests, dealt by name (one job took 852 s warm and passed 15 minutes on
# a cold cache); tools are the targets that need
# clang, ld.lld, LLVM's tools and gdb (the CI job installs them for it alone);
# wasm is the WebAssembly target: it needs clang, zig, wat2wasm and, for its
# GPU test, the pinned wgpu-native library and a Vulkan adapter (lavapipe), which
# no other part installs; tiny are the hand-assembled Switch programs (the tiny program, eh, ret,
# spin), three of which run a second time in trampoline mode: with the rest
# they passed 15 minutes on a hosted macOS runner.
# Usage: tests-relift-e2e.sh [slow|gb|gb-1|gb-2|n64|linux|linux-build|linux-corpus-1..6|linux-dynamic|linux-small|mods|tools|tiny|wasm|ps3|rest]
# The targets that build Switch programs run a second time with emit.trampoline.
. "$(dirname "$0")/lib.sh"

slow=(e2e_hotload)
gb=(e2e_gb)
n64=(e2e_n64)
linux=(e2e_linux)
mods=(e2e_mods)
tools=(e2e_diff e2e_nds_timing)
tiny=(e2e e2e_eh e2e_ret e2e_spin)
wasm=(e2e_wasm)
ps3=(e2e_ps3)
orbis=0
if [ "$(uname -s):$(uname -m)" = Linux:x86_64 ]; then
  orbis=1
fi

all=()
case ${1:-all} in
  orbis-build | orbis-[1-3])
    [ "$orbis" = 1 ] || { echo "Orbis shards require Linux x86-64" >&2; exit 2; }
    if [ -n "${E2E_BUILD_DIR:-}" ]; then
      all=(e2e_orbis)
    fi
    ;;
  linux-corpus-[1-6] | linux-dynamic | linux-small)
    if [ -n "${E2E_BUILD_DIR:-}" ]; then
      all=(e2e_linux)
    fi
    ;;
esac

if [ ${#all[@]} -eq 0 ]; then
  list=$(meta_jq '.packages[] | select(.name == "relift") | .targets[] | select(.kind | index("test")) | .name | select(startswith("e2e"))')
  while read -r name; do
    all+=("$name")
  done <<<"$list"

  for name in "${slow[@]}" "${gb[@]}" "${n64[@]}" "${linux[@]}" "${mods[@]}" "${tools[@]}" "${tiny[@]}" "${wasm[@]}" "${ps3[@]}" e2e_orbis; do
    case " ${all[*]} " in
      *" $name "*) ;;
      *) echo "tests-relift-e2e.sh lists $name in a part, but relift has no such e2e target" >&2; exit 1 ;;
    esac
  done
fi

if [ -n "${RELIFT_APPIMAGE_RUNTIME:-}" ]; then
  [ -e "$RELIFT_APPIMAGE_RUNTIME" ] || { echo "RELIFT_APPIMAGE_RUNTIME $RELIFT_APPIMAGE_RUNTIME does not exist" >&2; exit 1; }
  export RELIFT_APPIMAGE_RUNTIME
fi

# The WebAssembly GPU test links the pinned wgpu-native release.
if [ "${1:-all}" = wasm ] && [ -z "${RELIFT_WGPU_NATIVE:-}" ]; then
  RELIFT_WGPU_NATIVE=$(wgpu_native_lib)
  export RELIFT_WGPU_NATIVE
fi

if [ -n "${RELIFT_HARNESS_DIR:-}" ] && [ "${1:-all}" != linux-plan ]; then
  exec python3 -I scripts/ci/linux_harness.py "$1"
fi
args=()
for name in "${all[@]}"; do
  part=rest
  for s in "${slow[@]}"; do
    [ "$s" != "$name" ] || part=slow
  done
  for s in "${gb[@]}"; do
    [ "$s" != "$name" ] || part=gb
  done
  for s in "${n64[@]}"; do
    [ "$s" != "$name" ] || part=n64
  done
  for s in "${tools[@]}"; do
    [ "$s" != "$name" ] || part=tools
  done
  for s in "${tiny[@]}"; do
    [ "$s" != "$name" ] || part=tiny
  done
  for s in "${wasm[@]}"; do
    [ "$s" != "$name" ] || part=wasm
  done
  for s in "${ps3[@]}"; do
    [ "$s" != "$name" ] || part=ps3
  done
  for s in "${linux[@]}"; do
    [ "$s" != "$name" ] || part=linux
  done
  for s in "${mods[@]}"; do
    [ "$s" != "$name" ] || part=mods
  done
  if [ "$orbis" = 1 ] && [ "$name" = e2e_orbis ]; then
    part=orbis
  fi
  case ${1:-all} in
    linux-plan)
      case $part in linux|orbis) ;; *) printf '%s %s\n' "$name" "$part" ;; esac
      ;;
    all) args+=(--test "$name") ;;
    orbis-build | orbis-[1-3]) [ "$part" != orbis ] || args+=(--test "$name") ;;
    slow | gb | n64 | linux | mods | tools | tiny | wasm | ps3 | rest) [ "$part" != "$1" ] || args+=(--test "$name") ;;
    gb-1 | gb-2) [ "$part" != gb ] || args+=(--test "$name") ;;
    linux-corpus-[1-6] | linux-dynamic | linux-small | linux-build | linux-ci-build) [ "$part" != linux ] || args+=(--test "$name") ;;
    *) echo "usage: tests-relift-e2e.sh [slow|gb|gb-1|gb-2|n64|linux|linux-build|linux-ci-build|linux-corpus-1..6|linux-dynamic|linux-small|mods|tools|tiny|wasm|ps3|orbis-build|orbis-1|orbis-2|orbis-3|rest]" >&2; exit 2 ;;
  esac
done
if [ "${1:-all}" = linux-plan ]; then exit 0; fi
[ ${#args[@]} -gt 0 ] || { echo "no e2e targets selected" >&2; exit 1; }

# Build the shard binaries and relift together. A cold Rust build uses six
# minutes of a hosted Mac's fifteen before any cartridge build starts.
case ${1:-all} in
  orbis-build | linux-build | linux-ci-build)
    if [ "$1" = orbis-build ]; then
      out=${E2E_BUILD_DIR:-$CI_WORK/e2e-orbis-build}
      targets=(e2e_orbis)
    else
      out=${E2E_BUILD_DIR:-$CI_WORK/e2e-linux-build}
      targets=(e2e_linux)
    fi
    if [ "$1" = linux-build ]; then
      rm -rf "$out"
    fi
    mkdir -p "$out"
    if [ "$1" = linux-build ]; then
      targets+=(e2e_gb)
    fi
    tests=()
    for target in "${targets[@]}"; do
      tests+=(--test "$target")
    done
    cargo test -p relift --locked "${tests[@]}" --no-run --timings --message-format json >"$out/build.json"
    for target in "${targets[@]}"; do
      exe=$(jq -er --arg name "$target" 'select(.reason == "compiler-artifact" and .target.name == $name and .executable) | .executable' "$out/build.json")
      cp "$exe" "$out/$target"
    done
    rm "$out/build.json"
    cp "${CARGO_TARGET_DIR:-$ROOT/target}/debug/relift" "$out/relift"
    ls -l "$out"
    exit 0
    ;;
esac

# Run downloaded binaries in the package directory, just as cargo does.
e2e_list() {
  if [ -n "${E2E_BUILD_DIR:-}" ]; then
    (cd "$ROOT/relift" && chmod +x "$E2E_BUILD_DIR/$1" && "$E2E_BUILD_DIR/$1" --list --format terse)
  else
    cargo test -p relift --locked "${args[@]}" -- --list --format terse
  fi | sed -n 's/: test$//p' | LC_ALL=C sort
}

e2e_run() {
  local target=$1 tmp="$CI_WORK/$1-tmp"
  if [ -n "${E2E_BUILD_DIR:-}" ]; then
    local -a fixture_env=()
    if [[ $target == e2e_linux && -z ${RELIFT_E2E_CORPUS_PART:-} ]]; then
      fixture_env=("RELIFT_LIBRARY_FIXTURE_DIR=$ROOT/guests/linux/guest/library")
    fi
    chmod +x "$E2E_BUILD_DIR/$target" "$E2E_BUILD_DIR/relift"
    mkdir -p "$tmp"
    (cd "$ROOT/relift" && env RELIFT_TEST_BIN="$E2E_BUILD_DIR/relift" RELIFT_TEST_TMP="$tmp" "${fixture_env[@]}" \
      "$E2E_BUILD_DIR/$target" --nocapture --exact "${names[@]}" | tee "$CI_WORK/$target.out")
    grep -Eq '^test result: ok\. [1-9][0-9]* passed' "$CI_WORK/$target.out"
  else
    cargo test -p relift --locked "${args[@]}" -- --exact "${names[@]}"
  fi
}

# gb-1 and gb-2: the gb targets' tests in name order, every other one to each
# part, so every test runs in exactly one of them.
case ${1:-all} in
  orbis-[1-3])
    dir=$ROOT/scripts/ci/fixtures
    assigned=$(LC_ALL=C sort "$dir/orbis-1.txt" "$dir/orbis-2.txt" "$dir/orbis-3.txt")
    if [ -n "$(uniq -d <<<"$assigned")" ]; then
      echo "Orbis shard inventory contains duplicate names" >&2
      uniq -d <<<"$assigned" >&2
      exit 1
    fi
    listed=$(e2e_list e2e_orbis)
    if ! diff -u --label binary --label shards <(printf '%s\n' "$listed") <(printf '%s\n' "$assigned"); then
      echo "Orbis shard inventory does not match the test binary" >&2
      exit 1
    fi
    mapfile -t names < "$dir/$1.txt"
    [ ${#names[@]} -gt 0 ] || { echo "Orbis shard $1 is empty" >&2; exit 1; }
    echo "part $1: ${#names[@]} tests: ${names[*]}"
    RUST_TEST_THREADS=4 e2e_run e2e_orbis
    exit
    ;;
  gb-1 | gb-2)
    want=${1#gb-}
    names=()
    i=0
    while read -r t; do
      i=$((i + 1))
      [ $(((i - 1) % 2 + 1)) != "$want" ] || names+=("$t")
    done < <(e2e_list e2e_gb)
    [ ${#names[@]} -gt 0 ] || { echo "tests-relift-e2e.sh: part $1 has no tests" >&2; exit 1; }
    echo "part $1: ${#names[@]} of $i tests: ${names[*]}"
    e2e_run e2e_gb
    exit
    ;;
esac

# Split the static corpus, dynamic program and remaining Linux tests into
# disjoint jobs: together on four cores they took over 15 minutes.
case ${1:-all} in
  linux-corpus-[1-6] | linux-dynamic | linux-small)
    corpus=corpus_programs_print_what_they_printed_on_arm64_linux
    dynamic=dynamic_corpus_programs_print_what_they_printed_on_arm64_linux
    case $1 in
      linux-corpus-[1-6]) names=("$corpus"); export RELIFT_E2E_CORPUS_PART="${1#linux-corpus-}/6" ;;
      linux-dynamic) names=("$dynamic") ;;
      linux-small)
        names=()
        while read -r t; do
          [ "$t" = "$corpus" ] || [ "$t" = "$dynamic" ] || names+=("$t")
        done < <(e2e_list e2e_linux)
        ;;
    esac
    [ ${#names[@]} -gt 0 ] || { echo "tests-relift-e2e.sh: part $1 has no tests" >&2; exit 1; }
    echo "part $1: ${names[*]}"
    if [ "$1" = linux-small ]; then
      (
        RELIFT_TEST_LINUX_CACHE=$(mktemp -d "$CI_WORK/linux-small.XXXXXXXX")
        export RELIFT_TEST_LINUX_CACHE
        trap 'rm -rf -- "$RELIFT_TEST_LINUX_CACHE"' EXIT
        e2e_run e2e_linux
      )
    else
      e2e_run e2e_linux
    fi
    exit
    ;;
esac

# The devkitPro build of the NDS arbitration cartridge runs in its own job
# (nds-timing-sdk.sh arb, which builds the ROM in the devkitPro image); here
# it is left out by name, not skipped, so RELIFT_CI can fail every skip.
cargo test -p relift --locked "${args[@]}" -- --skip main_ram_waits_for_the_other_cpus_stream_to_end_as_on_the_consoles \
  --skip the_basic_program_sample_prints_and_starts --skip the_newlib_heap_sample_allocates_within_its_heap

# The targets whose programs exercise control flow that trampoline mode changes (unwinding,
# returns to rewritten addresses, missed calls, the tiny program) run again with every return
# through dispatch (emit.trampoline); their output must not change. Nothing else is repeated:
# the Linux corpus check runs every program in both modes.
both=()
for name in "${all[@]}"; do
  case " e2e e2e_eh e2e_ret e2e_hotload " in
    *" $name "*)
      for a in "${args[@]}"; do
        [ "$a" != "$name" ] || both+=(--test "$name")
      done ;;
  esac
done
if [ ${#both[@]} -gt 0 ]; then
  RELIFT_EMIT_TRAMPOLINE=true cargo test -p relift --locked "${both[@]}"
fi
