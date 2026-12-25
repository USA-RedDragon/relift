#!/usr/bin/env bash
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
jdk8=${JDK8:-/usr/lib/jvm/java-8-openjdk}
jdk21=${JDK21:-/usr/lib/jvm/java-21-openjdk}
work=$(mktemp -d "${TMPDIR:?set TMPDIR}/jvmfx.XXXXXX")
trap 'rm -rf "$work"' EXIT

rm -rf "$here/classes"
for t in 1.1 1.4; do
  out="$here/classes/v$t"
  mkdir -p "$out"
  "$jdk8/bin/javac" -nowarn -g:none -source 1.3 -target "$t" -d "$out" \
    "$here"/java/ops/*.java "$here"/java/fx/*.java
done
mkdir -p "$work/oracle"
"$jdk21/bin/javac" -nowarn -cp "$here/classes/v1.1" -d "$work/oracle" "$here/java/oracle/Oracle.java"
"$jdk21/bin/java" -cp "$work/oracle:$here/classes/v1.1" oracle.Oracle ops.Ops ops.Objs > "$here/cases.jsonl"
(cd "$here/classes" && find . -name '*.class' | LC_ALL=C sort > "$work/list")
(cd "$here/classes" && python3 -I "$here/classdump.py" $(cat "$work/list")) > "$here/classes.tsv"
wc -l "$here/cases.jsonl" "$here/classes.tsv"
