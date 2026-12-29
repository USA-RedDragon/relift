#!/bin/sh
# Records the expected output of the i386 corpus builds by running them
# natively under `setarch i386` (uname reports i686, as on a 32-bit system): this PC's kernel runs 32-bit programs (CONFIG_IA32_EMULATION), so
# the native run is the oracle. Writes expected.i386.stdout and
# expected.i386.exit next to each program's source.
#
#   record_i386.sh OUT_DIR [NAME...]
set -eu
here=$(cd "$(dirname "$0")" && pwd)
. "$here/run_tmp.sh"
out=${1:?usage: record_i386.sh OUT_DIR [NAME...]}
shift
if [ $# -eq 0 ]; then
    set -- $(for d in "$here"/*/; do basename "$d"; done)
fi
for name in "$@"; do
    dir=$here/$name
    [ -f "$out/$name.static" ] || continue
    work=$out/native/$name
    mkdir -p "$work"
    set --
    if [ -f "$dir/args" ]; then
        while IFS= read -r a; do set -- "$@" "$a"; done < "$dir/args"
    fi
    envs=
    [ -f "$dir/env" ] && envs=$(cat "$dir/env")
    code=0
    corpus_run setarch i386 env $envs "$out/$name.static" "$@" > "$work/stdout" || code=$?
    [ "$code" != 125 ] || exit "$code"
    mv "$work/stdout" "$dir/expected.i386.stdout"
    echo "$code" > "$dir/expected.i386.exit"
    rmdir "$work"
done
