#!/usr/bin/env bash
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
java_guest="$here/../../../../java/guest"
jdk8=${JDK8:-/usr/lib/jvm/java-8-openjdk}
d8=${D8:-/opt/android-sdk/build-tools/36.0.0/d8}
lib_src="$java_guest/library/src"
fx_src="$java_guest/tests/fixtures/java"
work=$(mktemp -d "${TMPDIR:-/tmp}/relift-android-fx.XXXXXX")
trap 'rm -rf "$work"' EXIT
rm -rf "$here/dex"
mkdir -p "$here/dex" "$work/lib"
(cd "$lib_src" && find . -name '*.java' | LC_ALL=C sort > "$work/lib.list")
(cd "$lib_src" && "$jdk8/bin/javac" -nowarn -g -source 1.3 -target 1.1 -encoding UTF-8 \
  -bootclasspath "$lib_src" -sourcepath "$lib_src" -d "$work/lib" @"$work/lib.list")
(cd "$work/lib" && find . -name '*.class' | LC_ALL=C sort > "$work/libc.list")
mkdir -p "$here/dex/library"
(cd "$work/lib" && "$d8" --min-api 21 --debug --output "$here/dex/library" @"$work/libc.list")
for src in "$fx_src"/*.java; do
  name=$(basename "$src" .java)
  mkdir -p "$work/fx/$name" "$here/dex/$name"
  "$jdk8/bin/javac" -nowarn -g -source 1.3 -target 1.1 -encoding UTF-8 \
    -bootclasspath "$lib_src" -sourcepath "$lib_src" -implicit:none -d "$work/fx/$name" "$src"
  (cd "$work/fx/$name" && find . -name '*.class' | LC_ALL=C sort > "$work/$name.list")
  (cd "$work/fx/$name" && "$d8" --min-api 21 --debug --classpath "$work/lib" \
    --output "$here/dex/$name" @"$work/$name.list")
done
find "$here/dex" -name '*.dex' | LC_ALL=C sort
