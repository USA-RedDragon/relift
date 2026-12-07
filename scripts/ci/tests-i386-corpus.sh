#!/usr/bin/env bash
# Part PART of PARTS of the i386 (ARCH i386, the default) or x86-64 (ARCH x86_64) Linux corpus: every program of
# guests/linux/guest/corpus built for that CPU with zig (static and static-PIE, Go with GOARCH=386 or amd64), lifted,
# linked with the runtime and run by relift, its output compared with the
# expected.i386.* or expected.x86_64.* files that record_i386.sh or record_x64.sh took from a native run, in the auto mode
# (I386_MODES, default auto; all.sh's local i386-corpus-cold job runs every program cold). The programs are dealt to the parts by name, so a
# new program lands in exactly one.
# Usage: tests-i386-corpus.sh PART [PARTS [ARCH]]
. "$(dirname "$0")/lib.sh"

part=${1:?usage: tests-i386-corpus.sh PART [PARTS [ARCH]]}
parts=${2:-24}
arch=${3:-i386}
case $arch in
  i386) corpus_target=x86-linux-musl ;;
  x86_64) corpus_target=x86_64-linux-musl ;;
  *) echo "tests-i386-corpus.sh: ARCH is i386 or x86_64" >&2; exit 2 ;;
esac
[ "$part" -ge 1 ] && [ "$part" -le "$parts" ] || { echo "tests-i386-corpus.sh: part $part is not in 1..$parts" >&2; exit 2; }

target=${CARGO_TARGET_DIR:-target}
cargo build --locked -p relift

# Each part its own folders: all.sh runs the parts at once in one CI_WORK.
out="$CI_WORK/$arch-corpus-$part"
work="$CI_WORK/$arch-work-$part"
rm -rf "$out" "$work"
TARGET=$corpus_target sh guests/linux/guest/corpus/build.sh "$out"

# Auto mode takes every static and static-PIE program, C++ included; the cold mode (all.sh's local
# i386-corpus-cold) runs the same programs with the cold copy.
mapfile -t all < <(ls "$out" | grep -E '\.(static|pie)$' | LC_ALL=C sort)
# A program that takes most of a part on its own gets a part of its own: the
# first parts, one each. The others are dealt round-robin over the parts left.
# With one part (all.sh's i386-corpus-cold) every program runs in it.
alone=()
[ "$arch" != i386 ] || alone=(floats.static go_goroutines.static go_growstack.static go_hello.static go_maxprocs.static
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
export RELIFT="$bin/debug/relift" TARGET=$corpus_target RELIFT_CHECK_MODES="${I386_MODES:-auto}" RELIFT_AUDIO=null
# x86_64 runs one program at a time: two builds at once compiling the same libc shards into the shared
# object store failed with "unable to rename temporary ...o.tmp" (every part, the temporary gone before its rename).
jobs=${CI_JOBS:-2}
[ "$arch" != x86_64 ] || jobs=1
printf '%s\n' "${picked[@]}" |
  xargs -P "$jobs" -I{} sh guests/linux/guest/corpus/check.sh "$out" "$work/{}" {}
