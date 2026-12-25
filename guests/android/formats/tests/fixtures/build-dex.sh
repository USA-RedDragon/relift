#!/bin/sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
bt=${ANDROID_BUILD_TOOLS:-/opt/android-sdk/build-tools/36.0.0}
lib=${ANDROID_JAR:-/opt/android-sdk/platforms/android-36/android.jar}
work=${TMPDIR:-$here}/dexfx.$$
mkdir -p "$work/classes"
trap 'rm -rf "$work"' EXIT

javac --release 11 -g -d "$work/classes" "$here"/java/fx/*.java
find "$work/classes" -name '*.class' | sort > "$work/list"

for api in 26 21; do
    out="$work/out$api"
    mkdir -p "$out"
    "$bt/d8" --lib "$lib" --min-api "$api" --output "$out" $(cat "$work/list")
    cp "$out/classes.dex" "$here/fx-api$api.dex"
done
out="$work/custom"
mkdir -p "$out"
"$bt/d8" --lib "$lib" --min-api 26 --no-desugaring --output "$out" "$work"/classes/fx/Lambdas*.class
cp "$out/classes.dex" "$here/fx-custom.dex"
ls -l "$here"/fx-api*.dex
