#!/usr/bin/env bash
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
jdk8=${JDK8:-/usr/lib/jvm/java-8-openjdk}
jdk21=${JDK21:-/usr/lib/jvm/java-21-openjdk}
work=$(mktemp -d "${TMPDIR:?set TMPDIR}/javafx.XXXXXX")
trap 'rm -rf "$work"' EXIT
date=2000-01-01T00:00:02Z

pack() {
  local out=$1 dir=$2
  shift 2
  (cd "$dir" && find . -type f ! -path ./META-INF/MANIFEST.MF -printf '%P\n' | LC_ALL=C sort > "$work/list")
  rm -f "$here/$out"
  (cd "$dir" && "$jdk21/bin/jar" --create --file "$here/$out" --date "$date" --no-compress "$@" @"$work/list")
}

for t in 1.1 1.4 1.5; do
  mkdir -p "$work/ops-$t"
  "$jdk8/bin/javac" -nowarn -source 1.3 -target "$t" -d "$work/ops-$t" "$here/java/fx/Ops.java"
done
pack ops-v45.jar "$work/ops-1.1"
pack ops-v48.jar "$work/ops-1.4"
pack ops-v49.jar "$work/ops-1.5"

mkdir -p "$work/stubs" "$work/midlet/res" "$work/hidden"
"$jdk8/bin/javac" -nowarn -source 1.3 -target 1.1 -d "$work/stubs" $(find "$here/java/stubs" -name '*.java' | LC_ALL=C sort)
"$jdk8/bin/javac" -nowarn -source 1.3 -target 1.1 -cp "$work/stubs" -d "$work/midlet" $(find "$here/java/midlet" -name '*.java' | LC_ALL=C sort)
"$jdk8/bin/javac" -nowarn -source 1.3 -target 1.1 -d "$work/hidden" "$here/java/hidden/fx/midlet/Hidden.java"
cp "$work/hidden/fx/midlet/Hidden.class" "$work/midlet/res/h.dat"
printf '\x89PNG\r\n\x1a\n' > "$work/midlet/icon.png"
printf 'level data\n' > "$work/midlet/res/level1.txt"
pack midlet.jar "$work/midlet" --manifest "$here/java/midlet/MANIFEST.MF"
size=$(stat -c %s "$here/midlet.jar")
cat > "$here/midlet.jad" <<EOF
MIDlet-Name: Fixture Game
MIDlet-Version: 1.0.2
MIDlet-Vendor: relift
MIDlet-Jar-URL: midlet.jar
MIDlet-Jar-Size: $size
MIDlet-1: Fixture Game, /icon.png, fx.midlet.Game
MicroEdition-Profile: MIDP-2.0
MicroEdition-Configuration: CLDC-1.1
MIDlet-Description:   From the JAD	
EOF

