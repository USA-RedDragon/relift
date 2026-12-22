#!/bin/sh
# Runs every corpus program in $1 in the Windows test VM (windows-11-vm
# skill: WINVM_DIR set, its scripts in $VM_SCRIPTS) and writes <name>.out
# into $2 as run.sh does. $3 names the VM folder under C:\work.
set -u
bin=$1
out=$2
tag=${3:-corpus}
mkdir -p "$out"
S=$VM_SCRIPTS
"$S/vssh" "cmd /c if exist C:\\work\\$tag rmdir /s /q C:\\work\\$tag & mkdir C:\\work\\$tag\\bin C:\\work\\$tag\\work" >/dev/null
for f in "$bin"/*.exe "$bin"/*.dll; do
    [ -f "$f" ] && "$S/vscp" "$f" "vm:C:/work/$tag/bin/" >/dev/null
done
for exe in "$bin"/*.exe; do
    name=$(basename "$exe" .exe)
    "$S/vssh" "cmd /c cd /d C:\\work\\$tag\\work && set RELIFT_CORPUS=yes&& set RELIFT_JIT_VERIFY=1&& set RELIFT_STATS=1&& C:\\work\\$tag\\bin\\$name.exe one \"two words\" 3" >"$out/$name.out" 2>"$out/$name.err"
    echo "exit $?" >>"$out/$name.out"
done
