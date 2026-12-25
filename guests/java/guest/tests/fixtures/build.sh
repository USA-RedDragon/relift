#!/usr/bin/env bash
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
jdk8=${JDK8:-/usr/lib/jvm/java-8-openjdk}
java=${JAVA:-/usr/bin/java}
lib="$here/../../library/src"
rm -rf "$here/classes" "$here/expected"
mkdir -p "$here/classes" "$here/expected"
for src in "$here"/java/*.java; do
  name=$(basename "$src" .java)
  mkdir -p "$here/classes/$name"
  "$jdk8/bin/javac" -nowarn -g:none -source 1.3 -target 1.1 -encoding UTF-8 \
    -bootclasspath "$lib" -sourcepath "$lib" -implicit:none -d "$here/classes/$name" "$src"
  "$java" -Xshare:off -Dfile.encoding=UTF-8 -Dstdout.encoding=UTF-8 -cp "$here/classes/$name" "$name" \
    > "$here/expected/$name.out" 2>/dev/null || echo "exit $?" >> "$here/expected/$name.out"
done
ls "$here/expected"
