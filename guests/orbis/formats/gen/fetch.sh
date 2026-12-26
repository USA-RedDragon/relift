#!/bin/sh
set -eu
if [ $# -ne 1 ]; then
    echo "usage: guests/orbis/formats/gen/fetch.sh DEST" >&2
    exit 2
fi
dest=$1
grep -v '^#' guests/orbis/formats/gen/sources.txt | while read -r source kind repo rev path sum; do
    out="$dest/$source/$path"
    if ! echo "$sum  $out" | sha256sum -c --quiet - >/dev/null 2>&1; then
        mkdir -p "$(dirname "$out")"
        curl -fsSL --retry 3 -o "$out.part" "https://raw.githubusercontent.com/$repo/$rev/$path"
        echo "$sum  $out.part" | sha256sum -c --quiet -
        mv "$out.part" "$out"
    fi
done
echo "$dest"
