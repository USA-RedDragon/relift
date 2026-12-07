#!/bin/sh
# dolphin-refs.sh DOL OUTDIR SECONDS: a reference made twice with dolphin-frames.sh (the software renderer), kept only
# when both runs agree on every frame they both dumped (the last frame of each run is dropped: the timeout can cut
# it). Dolphin is not deterministic for a program that seeds from time(NULL) near a second boundary (gxSprites took
# another seed in one of two runs with the RTC pinned), so a single run can give a wrong reference silently.
here=$(cd "$(dirname "$0")" && pwd)
out=$2
rm -rf "$out.a" "$out.b"
"$here/dolphin-frames.sh" "$1" "$out.a" "$3" > /dev/null || exit 1
"$here/dolphin-frames.sh" "$1" "$out.b" "$3" > /dev/null || exit 1
python3 -I - "$out.a" "$out.b" <<'EOF' || { echo "dolphin-refs: the two runs disagree; kept both as $out.a and $out.b" >&2; exit 1; }
import glob, os, re, sys
import numpy as np
from PIL import Image
a, b = sys.argv[1:3]
num = lambda d: sorted(int(re.findall(r"(\d+)\.png$", f)[0]) for f in glob.glob(d + "/framedump_*.png"))
na, nb = num(a), num(b)
common = sorted(set(na[:-1]) & set(nb[:-1]))
if not common:
    sys.exit("no frames in common")
for n in common:
    fa, fb = (np.asarray(Image.open(f"{d}/framedump_{n}.png").convert("RGB")) for d in (a, b))
    if fa.shape != fb.shape or (fa != fb).any():
        sys.exit(f"frame {n} differs")
for d, ns in ((a, na), (b, nb)):
    os.remove(f"{d}/framedump_{ns[-1]}.png")
print(len(common))
EOF
rm -rf "$out.b" "$out"
mv "$out.a" "$out"
