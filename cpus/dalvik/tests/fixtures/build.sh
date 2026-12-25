#!/bin/sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
bt=${ANDROID_BUILD_TOOLS:-/opt/android-sdk/build-tools/36.0.0}
lib=${ANDROID_JAR:-/opt/android-sdk/platforms/android-36/android.jar}
work=$(mktemp -d "${TMPDIR:-$here}/dvkfx.XXXXXX")
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/classes" "$work/dex"
javac --release 11 -d "$work/classes" "$here"/java/ops/*.java
"$bt/d8" --lib "$lib" --min-api 26 --output "$work/dex" "$work/classes/ops/Ops.class"
cp "$work/dex/classes.dex" "$here/ops.dex"
java -cp "$work/classes" ops.Oracle > "$here/cases.jsonl"
"$bt/dexdump" -d "$here/ops.dex" > "$work/dump.txt"
python3 -I "$here/methods.py" "$here/ops.dex" "$work/dump.txt" > "$here/methods.tsv"
wc -l "$here/cases.jsonl" "$here/methods.tsv"
