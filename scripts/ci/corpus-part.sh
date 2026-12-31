set -euo pipefail
arch=$1 part=$2 parts=$3
shift 3
all=("$@")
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
[ "$parts" -eq 1 ] || [ "$parts" -ge "${#solo[@]}" ] || { echo "tests-i386-corpus.sh: $parts parts, but ${#solo[@]} programs each need one and the rest need more" >&2; exit 2; }
picked=()
if [ "$parts" -eq 1 ]; then
  picked=("${all[@]}")
elif [ "$parts" -eq "${#solo[@]}" ]; then
  picked=("${solo[$((part - 1))]}")
  for ((i=part-1; i<${#rest[@]}; i+=parts)); do
    picked+=("${rest[$i]}")
  done
elif [ "$part" -le "${#solo[@]}" ]; then
  picked=("${solo[$((part - 1))]}")
else
  shared=$((parts - ${#solo[@]}))
  for i in "${!rest[@]}"; do
    [ $((i % shared + 1 + ${#solo[@]})) -ne "$part" ] || picked+=("${rest[$i]}")
  done
fi
[ ${#picked[@]} -gt 0 ] || { echo "tests-i386-corpus.sh: no program for part $part" >&2; exit 1; }
printf '%s\n' "${picked[@]}"
