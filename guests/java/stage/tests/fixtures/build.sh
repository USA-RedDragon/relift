#!/usr/bin/env bash
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
jdk8=${JDK8:-/usr/lib/jvm/java-8-openjdk}
lib="$here/../../../../../runtime/cpus/jvm/classes"
work="$here/classes"
rm -rf "$work"
mkdir -p "$work"
(cd "$here/java" && find . -name '*.java' | LC_ALL=C sort > "$work/.list")
(cd "$here/java" && "$jdk8/bin/javac" -nowarn -g:none -source 1.3 -target 1.1 -encoding UTF-8 \
  -bootclasspath "$lib" -d "$work" @"$work/.list")
rm "$work/.list"
rm -f "$here/hello.jar"
"$jdk8/bin/jar" cfm "$here/hello.jar" "$here/java/MANIFEST.MF" -C "$work" .
rm -rf "$work"
size=$(stat -c %s "$here/hello.jar")
cat > "$here/hello.jad" <<EOF
MIDlet-Name: Hello Fixture
MIDlet-Version: 1.0.0
MIDlet-Vendor: relift
MIDlet-Jar-URL: hello.jar
MIDlet-Jar-Size: $size
MIDlet-1: Hello, , fx.hello.Hello
MicroEdition-Profile: MIDP-2.0
MicroEdition-Configuration: CLDC-1.1
Fixture-Greeting: Hello from the JAD
EOF
