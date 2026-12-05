#!/bin/sh
# Records the expected output of the 32-bit PowerPC corpus builds
# (TARGET=powerpc-linux-musleabihf build.sh) by running them under
# qemu-ppc, whose default CPU is the 750 the lifter targets. The recording
# is a fact about the program, kept as a file; check.sh compares relift's
# run with it and never runs qemu itself. Writes expected.ppc.stdout and
# expected.ppc.exit next to each program's source.
#
#   record_ppc.sh OUT_DIR [NAME...]
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=$(cd "${1:?usage: record_ppc.sh OUT_DIR [NAME...]}" && pwd)
shift
qemu=${QEMU_PPC:-qemu-ppc}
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
    (cd "$work" && env TMPDIR="$work" $envs "$qemu" "$out/$name.static" "$@" > "$dir/expected.ppc.stdout" 2> /dev/null) || code=$?
    echo "$code" > "$dir/expected.ppc.exit"
    rm -rf "$work"
done
