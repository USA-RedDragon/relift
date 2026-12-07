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
# tiny are the hand-assembled Switch programs (the tiny program, eh, ret,
# spin), three of which run a second time in trampoline mode: with the rest
# they passed 15 minutes on a hosted macOS runner.
# Usage: tests-relift-e2e.sh [slow|gb|gb-1|gb-2|n64|linux|linux-build|linux-corpus-1..6|linux-dynamic|linux-small|mods|tools|tiny|rest]
# The targets that build Switch programs run a second time with emit.trampoline.
. "$(dirname "$0")/lib.sh"

slow=(e2e_hotload)
gb=(e2e_gb)
n64=(e2e_n64)
linux=(e2e_linux)
mods=(e2e_mods)
tools=(e2e_diff e2e_nds_timing)
tiny=(e2e e2e_eh e2e_ret e2e_spin)

all=()
while read -r name; do
  all+=("$name")
done < <(cargo metadata --no-deps --format-version 1 --locked |
  jq -r '.packages[] | select(.name == "relift") | .targets[] | select(.kind | index("test")) | .name | select(startswith("e2e"))')

for name in "${slow[@]}" "${gb[@]}" "${n64[@]}" "${linux[@]}" "${mods[@]}" "${tools[@]}" "${tiny[@]}"; do
  case " ${all[*]} " in
    *" $name "*) ;;
    *) echo "tests-relift-e2e.sh lists $name in a part, but relift has no such e2e target" >&2; exit 1 ;;
  esac
done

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
  for s in "${linux[@]}"; do
    [ "$s" != "$name" ] || part=linux
  done
  for s in "${mods[@]}"; do
    [ "$s" != "$name" ] || part=mods
  done
  case ${1:-all} in
    all) args+=(--test "$name") ;;
    slow | gb | n64 | linux | mods | tools | tiny | rest) [ "$part" != "$1" ] || args+=(--test "$name") ;;
    gb-1 | gb-2) [ "$part" != gb ] || args+=(--test "$name") ;;
    linux-corpus-[1-6] | linux-dynamic | linux-small | linux-build) [ "$part" != linux ] || args+=(--test "$name") ;;
    *) echo "usage: tests-relift-e2e.sh [slow|gb|gb-1|gb-2|n64|linux|linux-build|linux-corpus-1..6|linux-dynamic|linux-small|mods|tools|tiny|rest]" >&2; exit 2 ;;
  esac
done
[ ${#args[@]} -gt 0 ] || { echo "no e2e targets selected" >&2; exit 1; }

# gb-1 and gb-2: the gb targets' tests in name order, every other one to each
# part, so every test runs in exactly one of them.
case ${1:-all} in
  gb-1 | gb-2)
    want=${1#gb-}
    names=()
    i=0
    while read -r t; do
      i=$((i + 1))
      [ $(((i - 1) % 2 + 1)) != "$want" ] || names+=("$t")
    done < <(cargo test -p relift --locked "${args[@]}" -- --list --format terse | sed -n 's/: test$//p' | LC_ALL=C sort)
    [ ${#names[@]} -gt 0 ] || { echo "tests-relift-e2e.sh: part $1 has no tests" >&2; exit 1; }
    echo "part $1: ${#names[@]} of $i tests: ${names[*]}"
    cargo test -p relift --locked "${args[@]}" -- --exact "${names[@]}"
    exit
    ;;
esac

# linux-corpus, linux-dynamic and linux-small: the three tests of e2e_linux that
# take the time (the static corpus, the dynamic corpus) and the rest of its
# tests, each in a job of its own: together on four cores they took over 15
# minutes. Every test of the target runs in exactly one of the three.
# The names of the tests of the selected targets: from the build job's binary when there is one.
e2e_list() {
  if [ -n "${E2E_BUILD_DIR:-}" ]; then
    (cd "$ROOT/relift" && chmod +x "$E2E_BUILD_DIR/e2e_linux" && "$E2E_BUILD_DIR/e2e_linux" --list --format terse)
  else
    cargo test -p relift --locked "${args[@]}" -- --list --format terse
  fi | sed -n 's/: test$//p' | LC_ALL=C sort
}

# linux-build builds the e2e_linux test binary and relift once, into the directory
# E2E_BUILD_DIR (default $CI_WORK/e2e-linux-build); the other parts run that binary
# instead of building when E2E_BUILD_DIR is set: a cold build is 5 to 6 minutes
# of a hosted macOS runner's 15, in every part.
if [ "${1:-all}" = linux-build ]; then
  out=${E2E_BUILD_DIR:-$CI_WORK/e2e-linux-build}
  rm -rf "$out"
  mkdir -p "$out"
  exe=$(cargo test -p relift --locked --test e2e_linux --no-run --message-format json |
    python3 -I -c 'import json, sys
for line in sys.stdin:
    m = json.loads(line)
    if m.get("reason") == "compiler-artifact" and m.get("executable") and m["target"]["name"] == "e2e_linux":
        print(m["executable"])')
  [ -n "$exe" ] || { echo "no e2e_linux executable built" >&2; exit 1; }
  cargo build -p relift --locked --bin relift
  cp "$exe" "$out/e2e_linux"
  cp "${CARGO_TARGET_DIR:-$ROOT/target}/debug/relift" "$out/relift"
  ls -l "$out"
  exit 0
fi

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
        done < <(e2e_list)
        ;;
    esac
    [ ${#names[@]} -gt 0 ] || { echo "tests-relift-e2e.sh: part $1 has no tests" >&2; exit 1; }
    echo "part $1: ${names[*]}"
    if [ -n "${E2E_BUILD_DIR:-}" ]; then
      # The binaries the build job made, run in the package directory as cargo does; a part that
      # runs no test is a failure.
      chmod +x "$E2E_BUILD_DIR/e2e_linux" "$E2E_BUILD_DIR/relift"
      tmp="$CI_WORK/e2e-linux-tmp"
      mkdir -p "$tmp"
      (cd "$ROOT/relift" && RELIFT_TEST_BIN="$E2E_BUILD_DIR/relift" RELIFT_TEST_TMP="$tmp" \
        "$E2E_BUILD_DIR/e2e_linux" --nocapture --exact "${names[@]}" | tee "$CI_WORK/e2e-linux.out")
      grep -Eq '^test result: ok\. [1-9][0-9]* passed' "$CI_WORK/e2e-linux.out"
    else
      cargo test -p relift --locked "${args[@]}" -- --exact "${names[@]}"
    fi
    exit
    ;;
esac

# The devkitPro build of the NDS arbitration cartridge runs in its own job
# (nds-timing-sdk.sh arb, which builds the ROM in the devkitPro image); here
# it is left out by name, not skipped, so RELIFT_CI can fail every skip.
cargo test -p relift --locked "${args[@]}" -- --skip main_ram_waits_for_the_other_cpus_stream_to_end_as_on_the_consoles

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
