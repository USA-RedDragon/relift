#!/usr/bin/env bash
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
jdk8=${JDK8:-/usr/lib/jvm/java-8-openjdk}
rm -rf "$here/classes"
mkdir -p "$here/classes"
(cd "$here/src" && find . -name '*.java' | LC_ALL=C sort > "$here/classes/.list")
(cd "$here/src" && "$jdk8/bin/javac" -nowarn -g:none -source 1.3 -target 1.1 -encoding UTF-8 \
  -bootclasspath "$here/src" -sourcepath "$here/src" -d "$here/classes" @"$here/classes/.list")
rm "$here/classes/.list"
find "$here/classes" -name '*.class' | wc -l
