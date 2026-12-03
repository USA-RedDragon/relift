#!/usr/bin/env python3
"""render_check.py: render every picture of this folder with rsvg-convert, then again with three colors replaced (as rl_pad_svg does), and fail on a blank
picture or a theme that changes nothing. Exits 0 with a note when rsvg-convert is missing. Standard library only."""

import os
import re
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))


def retheme(svg):
    for token, value in (("body", "#a02020"), ("ctl", "#20a020"), ("glyph", "#2020a0")):
        svg = re.sub(r"var\(--rl-%s,[^)]*\)" % token, value, svg)
    return svg


def render(rsvg, svg):
    return subprocess.run([rsvg, "-b", "white", "-f", "png"], input=svg.encode(), capture_output=True, check=True).stdout


def main():
    rsvg = shutil.which("rsvg-convert")
    if not rsvg:
        print("skipped: no rsvg-convert")
        return 0
    failed = 0
    for name in sorted(f for f in os.listdir(HERE) if f.endswith(".svg")):
        with open(os.path.join(HERE, name), encoding="utf-8") as f:
            svg = f.read()
        plain = render(rsvg, svg)
        themed = render(rsvg, retheme(svg))
        if len(plain) < 4000:
            print("FAIL %s: blank" % name)
            failed = 1
        elif plain == themed:
            print("FAIL %s: the theme changed nothing" % name)
            failed = 1
        else:
            print("ok   %s" % name)
    return failed


sys.exit(main())
