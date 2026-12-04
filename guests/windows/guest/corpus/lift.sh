#!/bin/sh
# Lifts every corpus program in $1 with the relift binary $RELIFT into
# projects under $2 and copies each built image into $2/bin.
set -eu
bin=$(cd "$1" && pwd)
mkdir -p "$2/bin"
root=$(cd "$2" && pwd)
for exe in "$bin"/*.exe; do
    name=$(basename "$exe" .exe)
    mkdir -p "$root/projects/$name"
    (
        cd "$root/projects/$name"
        "$RELIFT" --cache-dir "$root/cache" import "$exe" >/dev/null
        "$RELIFT" --cache-dir "$root/cache" -q build $LIFT_FLAGS
        cp "$root/cache/projects/$name/build/windows-x64/bin/"*.exe "$root/cache/projects/$name/build/windows-x64/bin/"*.dll "$root/bin/"
    )
done
