#!/bin/sh
set -eu
nm_cmd=$1
shared=$2
shift 2
list=$(for a in "$@"; do
  "$nm_cmd" -g --defined-only "$a" 2>/dev/null | awk -v lib="$(basename "$a")" 'NF == 3 && $2 ~ /^[A-TX-Z]$/ { print $3, lib }' | sort -u
done)
count=$(printf '%s\n' "$list" | awk 'NF == 2' | wc -l)
if [ "$count" -eq 0 ]; then
  echo "symbols.sh: no symbols read from $*" >&2
  exit 1
fi
plain=$(printf '%s\n' "$list" | awk '$1 ~ /^_?rl_(dispatch_miss|dispatch_jump_miss|undefined|trap)$/')
if [ -n "$plain" ]; then
  echo "CPU layers defining the plain names lifted code calls, which must be macros for the layer's own symbols:" >&2
  printf '%s\n' "$plain" >&2
  exit 1
fi
dups=$(printf '%s\n' "$list" | awk -v shared="^_?($shared)\$" 'NF == 2 && $1 !~ shared { n[$1]++; libs[$1] = libs[$1] " " $2 } END { for (s in n) if (n[s] > 1) print s ":" libs[s] }' | sort)
if [ -n "$dups" ]; then
  echo "global symbols defined by more than one CPU layer:" >&2
  printf '%s\n' "$dups" >&2
  exit 1
fi
echo "cpu layer symbols: $count, none defined twice in $# archives"
