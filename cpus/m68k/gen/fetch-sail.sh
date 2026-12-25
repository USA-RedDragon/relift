#!/bin/sh
set -eu
if [ $# -ne 1 ]; then
    echo "usage: cpus/m68k/gen/fetch-sail.sh DEST" >&2
    exit 2
fi
dest=$1
m68k_sail=0b5a0b240f60f6a91e4dcceaeb9bd6a71ac51ae6
mkdir -p "$dest/model"
while read -r repo path sum; do
    case $repo in
        m68k-sail) url="https://raw.githubusercontent.com/pappadf/m68k-sail/$m68k_sail/$path"; out="$dest/${path}" ;;
        *) echo "unknown repository $repo" >&2; exit 1 ;;
    esac
    if [ -f "$out" ] && echo "$sum  $out" | sha256sum -c --quiet - >/dev/null 2>&1; then
        continue
    fi
    curl -fsSL --retry 3 -o "$out.part" "$url"
    echo "$sum  $out.part" | sha256sum -c --quiet -
    mv "$out.part" "$out"
done < cpus/m68k/gen/sources.txt
echo "$dest/model"
