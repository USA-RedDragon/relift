#!/bin/sh
set -eu
if [ $# -ne 1 ]; then
    echo "usage: cpus/riscv/gen/fetch-sail.sh DEST" >&2
    exit 2
fi
dest=$1
sail_riscv=23337e32c831e3cb569f5c3ffd7e3bfea1c62524
sail=c44944f11b71e5c9bd4b30cdbf79ea32f6dcf456
mkdir -p "$dest/lib" "$dest/model"
while read -r repo path sum; do
    case $repo in
        sail) url="https://raw.githubusercontent.com/rems-project/sail/$sail/$path"; out="$dest/lib/${path#lib/}" ;;
        sail-riscv) url="https://raw.githubusercontent.com/riscv/sail-riscv/$sail_riscv/$path"; out="$dest/model/${path#model/}" ;;
        *) echo "unknown repository $repo" >&2; exit 1 ;;
    esac
    mkdir -p "$(dirname "$out")"
    if [ -f "$out" ] && echo "$sum  $out" | sha256sum -c --quiet - >/dev/null 2>&1; then
        continue
    fi
    curl -fsSL --retry 3 -o "$out.part" "$url"
    echo "$sum  $out.part" | sha256sum -c --quiet -
    mv "$out.part" "$out"
done < cpus/riscv/gen/sources.txt
echo "$dest/lib $dest/model"
