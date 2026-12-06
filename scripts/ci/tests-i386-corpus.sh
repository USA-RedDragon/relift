#!/usr/bin/env bash
# Part PART of PARTS of the i386 Linux corpus: every program of guests/linux/guest/corpus built for i386 with zig
# (static and static-PIE, Go with GOARCH=386), lifted and run by relift, its output compared with the
# expected.i386.* files that record_i386.sh took from a native run, in the auto mode
# (I386_MODES, default auto; all.sh's local i386-corpus-cold job runs every program cold). The programs are dealt to the parts by name, so a
# new program lands in exactly one.
# Usage: tests-i386-corpus.sh PART [PARTS]
. "$(dirname "$0")/lib.sh"

part=${1:?usage: tests-i386-corpus.sh PART [PARTS]}
parts=${2:-24}
[ "$part" -ge 1 ] && [ "$part" -le "$parts" ] || { echo "tests-i386-corpus.sh: part $part is not in 1..$parts" >&2; exit 2; }

target=${CARGO_TARGET_DIR:-target}
cargo build --locked -p relift

# Each part its own folders: all.sh runs the parts at once in one CI_WORK.
out="$CI_WORK/i386-corpus-$part"
work="$CI_WORK/i386-work-$part"
rm -rf "$out" "$work"
TARGET=x86-linux-musl sh guests/linux/guest/corpus/build.sh "$out"

# Auto mode takes the programs that pass in it: the static non-C++ ones. PIE
# and C++ programs still need the cold copy (missed code in auto mode, an open
# item), so they run only in the cold mode (all.sh's local i386-corpus-cold).
if [ "${I386_MODES:-auto}" = cold ]; then
  mapfile -t all < <(ls "$out" | grep -E '\.(static|pie)$' | LC_ALL=C sort)
else
  mapfile -t all < <(ls "$out" | grep -E '\.static$' | grep -v '^cxx_' | LC_ALL=C sort)
fi
# A program that takes most of a part on its own gets a part of its own: the
# first parts, one each. The others are dealt round-robin over the parts left.
# With one part (all.sh's i386-corpus-cold) every program runs in it.
alone=(floats.static go_goroutines.static go_growstack.static go_hello.static go_maxprocs.static
  go_panics.static go_preempt.static go_timers.static)
solo=()
rest=()
for p in "${all[@]}"; do
  case " ${alone[*]} " in
    *" $p "*) solo+=("$p") ;;
    *) rest+=("$p") ;;
  esac
done
[ "$parts" -eq 1 ] || [ "$parts" -gt "${#solo[@]}" ] || { echo "tests-i386-corpus.sh: $parts parts, but ${#solo[@]} programs each need one and the rest need more" >&2; exit 2; }
picked=()
if [ "$parts" -eq 1 ]; then
  picked=("${all[@]}")
elif [ "$part" -le "${#solo[@]}" ]; then
  picked=("${solo[$((part - 1))]}")
else
  shared=$((parts - ${#solo[@]}))
  for i in "${!rest[@]}"; do
    [ $((i % shared + 1 + ${#solo[@]})) -ne "$part" ] || picked+=("${rest[$i]}")
  done
fi
[ ${#picked[@]} -gt 0 ] || { echo "tests-i386-corpus.sh: no program for part $part" >&2; exit 1; }
echo "part $part of $parts: ${picked[*]}"

case $target in /*) bin=$target ;; *) bin=$ROOT/$target ;; esac
export RELIFT="$bin/debug/relift" TARGET=x86-linux-musl RELIFT_CHECK_MODES="${I386_MODES:-auto}" RELIFT_AUDIO=null
printf '%s\n' "${picked[@]}" |
  xargs -P "${CI_JOBS:-2}" -I{} sh guests/linux/guest/corpus/check.sh "$out" "$work/{}" {}
