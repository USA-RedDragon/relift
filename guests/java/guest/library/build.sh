#!/usr/bin/env bash
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
jdk8=${JDK8:-/usr/lib/jvm/java-8-openjdk}
classes="$here/../../../../runtime/cpus/jvm/classes"
rm -rf "$classes"
mkdir -p "$classes"
(cd "$here/src" && find . -name '*.java' | LC_ALL=C sort > "$classes/.list")
(cd "$here/src" && "$jdk8/bin/javac" -nowarn -g:none -source 1.3 -target 1.1 -encoding UTF-8 \
  -bootclasspath "$here/src" -sourcepath "$here/src" -d "$classes" @"$classes/.list")
rm "$classes/.list"
find "$classes" -name '*.class' | wc -l
