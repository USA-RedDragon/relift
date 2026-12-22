import os
import resource
import signal
import subprocess
import sys
import tempfile
from pathlib import Path


DISC = "cue_sheet_lays_out_tracks_and_gaps"
XA = "xa_sectors_go_to_the_decoder_by_setmode_and_setfilter"


def restrict_fixture_size():
    signal.signal(signal.SIGXFSZ, signal.SIG_DFL)
    resource.setrlimit(resource.RLIMIT_FSIZE, (4096, 4096))


def check(binary, mode, fail=False):
    with tempfile.TemporaryDirectory() as path:
        base = Path(path)
        cwd = base / "cwd"
        scratch = base / "scratch"
        cwd.mkdir(mode=0o500)
        scratch.mkdir()
        env = os.environ.copy()
        for key in ("RELIFT_TEST_ONE", "RELIFT_TEST_NOFORK"):
            env.pop(key, None)
        env.update(TMPDIR=str(scratch), RELIFT_TEST_XID="0")
        if mode == "nofork":
            env["RELIFT_TEST_NOFORK"] = "1"
        if mode == "one":
            env["RELIFT_TEST_ONE"] = XA
        try:
            run = subprocess.run(
                [binary, DISC, XA], cwd=cwd, env=env, capture_output=True,
                text=True, timeout=30, preexec_fn=restrict_fixture_size if fail else None,
            )
            expected = 2 if fail else 0
            assert run.returncode == int(fail), run.stderr
            if mode != "one":
                prefix = "FAIL " if fail else "ok   "
                for name in (DISC, XA):
                    assert f"{prefix}{name} (" in run.stderr, run.stderr
                assert f"2 tests, {expected} failed" in run.stderr, run.stderr
            if fail:
                assert run.stderr.count(f"killed by signal {signal.SIGXFSZ}\n") == 2, run.stderr
            print(f"{mode}, {'file-size signal' if fail else 'normal exit'}: {run.returncode}\n{run.stderr}", end="")
            assert not list(cwd.iterdir()), f"{mode}: fixture written to cwd"
            leftovers = sorted(str(p.relative_to(scratch)) for p in scratch.rglob("*"))
            assert not leftovers, f"{mode}: fixture paths left after runner exit: {leftovers}"
        finally:
            cwd.chmod(0o700)


binary = Path(sys.argv[1]).resolve(strict=True)
for runner_mode in ("fork", "nofork", "one"):
    check(binary, runner_mode)
check(binary, "fork", fail=True)
