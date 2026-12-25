#!/bin/sh
set -eu
if [ $# -ne 1 ]; then
    echo "usage: guests/vita/nids/gen/fetch.sh DEST" >&2
    exit 2
fi
dest=$1
vita_headers=c00157c2abd6dfa05c126e7f2f4efb29e8431ba6
while read -r path sum; do
    url="https://raw.githubusercontent.com/vitasdk/vita-headers/$vita_headers/$path"
    out="$dest/$path"
    mkdir -p "$(dirname "$out")"
    curl -fsSL --retry 3 -o "$out" "$url"
    echo "$sum  $out" | sha256sum -c --quiet -
done < guests/vita/nids/gen/sources.txt
echo "$dest"
