#!/bin/sh
# Records the expected output of the x86-64 corpus builds by running them
# natively: this PC runs x86-64 programs, so the native run is the oracle.
# Writes expected.x86_64.stdout and expected.x86_64.exit next to each
# program's source.
#
#   record_x64.sh OUT_DIR [NAME...]
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=${1:?usage: record_x64.sh OUT_DIR [NAME...]}
shift
if [ $# -eq 0 ]; then
    set -- $(for d in "$here"/*/; do basename "$d"; done)
fi
for name in "$@"; do
    dir=$here/$name
    [ -f "$out/$name.static" ] || continue
    work=$out/native/$name
    rm -rf "$work"
    mkdir -p "$work"
    set --
    if [ -f "$dir/args" ]; then
        while IFS= read -r a; do set -- "$@" "$a"; done < "$dir/args"
    fi
    envs=
    [ -f "$dir/env" ] && envs=$(cat "$dir/env")
    code=0
    (cd "$work" && env TMPDIR="$work" $envs "$out/$name.static" "$@" > "$dir/expected.x86_64.stdout" 2> /dev/null) || code=$?
    echo "$code" > "$dir/expected.x86_64.exit"
    rm -rf "$work"
done
