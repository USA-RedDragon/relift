#!/bin/sh
set -eu
if [ $# -ne 1 ]; then
    echo "usage: cpus/x86/gen/fetch-model.sh DEST" >&2
    exit 2
fi
dest=$1
commit=1829cb6ecc5f924b0fd920582953a2402357a12a
if [ ! -d "$dest/.git" ]; then
    git init -q "$dest"
    git -C "$dest" remote add origin https://github.com/shina-lab/sail-x86
fi
git -C "$dest" fetch -q --depth 1 origin "$commit"
git -C "$dest" checkout -q --detach "$commit"
echo "$dest/model"
