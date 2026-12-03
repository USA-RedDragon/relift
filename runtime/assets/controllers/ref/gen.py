#!/usr/bin/env python3
"""gen.py: writes the reference renderings core/tests/test_svgr.c compares the rasterizer with: every controller picture of
runtime/assets/controllers/ drawn by rsvg-convert, 480 px wide on a #808080 background. The pictures' CSS variables are
replaced by their fallbacks first (librsvg has no variables) and the keyboard's key labels are left out (the rasterizer
hands text to its caller). Run it from any folder after a picture changes; it needs rsvg-convert. Standard library only."""

import os
import re
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
PICS = os.path.join(HERE, "..")
MODELS = ["kbm", "xbox360", "xboxone", "xboxseries", "ds4", "dualsense", "switchpro", "steam2015", "steam2026", "steamdeck"]


def main():
    rsvg = shutil.which("rsvg-convert")
    if not rsvg:
        sys.stderr.write("gen.py: rsvg-convert is missing\n")
        return 1
    for m in MODELS:
        with open(os.path.join(PICS, m + ".svg"), encoding="utf-8") as f:
            svg = f.read()
        svg = re.sub(r"<text[^>]*>[^<]*</text>", "", svg)
        svg = re.sub(r"var\(--rl-[a-z0-9-]*,([^)]*)\)", r"\1", svg)
        png = subprocess.run([rsvg, "-b", "#808080", "-w", "480", "-f", "png"], input=svg.encode(), capture_output=True, check=True).stdout
        with open(os.path.join(HERE, m + ".png"), "wb") as f:
            f.write(png)
    return 0


sys.exit(main())
