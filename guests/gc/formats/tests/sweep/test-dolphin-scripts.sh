#!/bin/sh
# test-dolphin-scripts.sh: checks how dolphin-frames.sh (and so dolphin-refs.sh) starts and stops Dolphin, with a
# stand-in dolphin-emu first on PATH that records its core-dump limit and the signal that ends it. Dolphin must run
# with core dumps off (ulimit -c 0) and be stopped with SIGTERM at the time limit, never SIGKILL or SIGABRT.
# Needs xvfb-run. Exit status 0 when every check passes.
set -u
here=$(cd "$(dirname "$0")" && pwd)
t=$(mktemp -d "${TMPDIR:-$HOME/.cache}/dolphin-scripts.XXXXXX") || exit 1
trap 'rm -rf "$t"' EXIT
mkdir -p "$t/bin" "$t/user"
cat > "$t/bin/dolphin-emu" <<'EOF'
#!/bin/sh
# Stand-in: $2 is the user folder (dolphin-frames.sh passes -u first).
u=$2
mkdir -p "$u/Logs" "$u/Dump/Frames"
echo "Core/HW/VideoInterface.cpp stand-in" > "$u/Logs/dolphin.log"
echo "core $(ulimit -c)" > "$u/probe"
cp "$u/frame.png" "$u/Dump/Frames/framedump_1.png"
trap 'echo TERM >> "$u/probe"; exit 0' TERM
while :; do sleep 0.1; done
EOF
chmod +x "$t/bin/dolphin-emu"
python3 -I -c "from PIL import Image; Image.new('RGB', (4, 4)).save('$t/user/frame.png')" || exit 1
ulimit -c unlimited 2>/dev/null || ulimit -c 1024
fail=0
PATH="$t/bin:$PATH" DOLPHIN_USER="$t/user" "$here/dolphin-frames.sh" "$t/x.dol" "$t/out" 2 > /dev/null
grep -qx "core 0" "$t/user/probe" || { echo "FAIL: Dolphin ran with core dumps on ($(head -1 "$t/user/probe"))"; fail=1; }
grep -qx "TERM" "$t/user/probe" || { echo "FAIL: Dolphin was not stopped with SIGTERM"; fail=1; }
[ -f "$t/out/framedump_1.png" ] || { echo "FAIL: the frame was not kept"; fail=1; }
[ "$(ulimit -c)" != 0 ] || { echo "FAIL: the caller's core limit changed"; fail=1; }
[ $fail = 0 ] && echo "dolphin scripts: ok"
exit $fail
