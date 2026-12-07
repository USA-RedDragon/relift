#!/usr/bin/env python3
"""Tests capture_watch.sh: a run whose captures stop is killed as frozen, unless ALIVE names a path being written (a
frame trace in progress), which counts as progress. Standard library only."""

import os
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
WATCH = os.path.join(HERE, "capture_watch.sh")


def run(alive_writer):
    with tempfile.TemporaryDirectory() as d:
        cap = os.path.join(d, "cap")
        trace = os.path.join(d, "trace")
        os.mkdir(cap)
        os.mkdir(trace)
        with open(os.path.join(cap, "frame-000060-1ms.png"), "wb") as f:
            f.write(b"one")
        game = subprocess.Popen(["sleep", "30"])
        env = dict(os.environ, STEP="1", FREEZE="3", FIRST="3", ALIVE=trace)
        w = subprocess.Popen(["bash", WATCH, str(game.pid), cap], env=env, stdout=subprocess.PIPE, text=True)
        start = time.monotonic()
        k = 0
        while w.poll() is None and time.monotonic() - start < 8:
            if alive_writer:
                with open(os.path.join(trace, "trace.jsonl"), "a") as f:
                    f.write("x\n")
                k += 1
            time.sleep(0.5)
        still = w.poll() is None
        if still:
            game.kill()
        out = w.communicate(timeout=20)[0]
        game.wait()
        return still, out


def main():
    still, out = run(False)
    assert not still and "frozen at frame-000060" in out, (still, out)
    still, out = run(True)
    assert still, out
    print("capture_watch: ok")


if __name__ == "__main__":
    sys.exit(main())
