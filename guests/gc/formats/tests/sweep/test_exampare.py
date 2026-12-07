#!/usr/bin/env python3
"""test_exampare.py: exampare.py compares relift copy N with Dolphin dump N, even when another dump is closer.

Run: python3 -I test_exampare.py (needs numpy and Pillow). Exit status 0 when every check passes."""
import os, subprocess, sys, tempfile
import numpy as np
from PIL import Image

here = os.path.dirname(os.path.abspath(__file__))


def frame(v):
    return Image.fromarray(np.full((480, 640, 3), v, np.uint8))


with tempfile.TemporaryDirectory() as t:
    ours, dol, out = (os.path.join(t, d) for d in ("ours", "dol", "out"))
    os.makedirs(ours), os.makedirs(dol)
    # relift copy 3 equals Dolphin dump 2 exactly; dump 3 (the same copy) differs by 10 everywhere.
    frame(100).save(os.path.join(ours, "gc-frame-3.png"))
    for k, v in ((1, 50), (2, 100), (3, 110), (4, 200)):
        frame(v).save(os.path.join(dol, "framedump_%d.png" % k))
    run = lambda env: subprocess.run([sys.executable, "-I", os.path.join(here, "exampare.py"), "x", ours, dol, out, "3"],
                                     capture_output=True, text=True, env=env, check=True).stdout.split()
    env = {k: v for k, v in os.environ.items() if not k.startswith("EXAMPARE")}
    same = run(env)
    search = run(dict(env, EXAMPARE_SEARCH="1"))
    ok = True
    if same[2:4] != ["3", "10.000"]:
        print("FAIL: copy 3 was not compared with dump 3:", same); ok = False
    if search[2:4] != ["2", "0.000"]:
        print("FAIL: EXAMPARE_SEARCH=1 did not find the best dump:", search); ok = False
    print("exampare: ok" if ok else "exampare: FAILED")
    sys.exit(0 if ok else 1)
