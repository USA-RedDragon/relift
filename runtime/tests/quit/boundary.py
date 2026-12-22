"""Run Linux process-boundary regressions, each with an independent timeout."""
import subprocess
import time
import sys
import tempfile
from pathlib import Path

tests = Path(__file__).resolve().parent
core = tests.parents[1] / "core"
with tempfile.TemporaryDirectory() as directory:
    root = Path(directory)
    exe = root / "boundary"
    build = ["clang", "-std=c11", "-D_GNU_SOURCE", "-DRL_BUILDING_RUNTIME",
             "-DRL_STATIC_RUNTIME", "-Wall", "-Wextra", "-Werror", "-I.", "-Iinclude",
             "-DRL_TEST_GPU_FORWARD", "-I../gpuapi/lp64", "../gpuapi/lp64/tg64.c",
             "-ffunction-sections", "-Wl,--gc-sections", tests / "boundary.c",
             "finish.c", "window.c", "prefetch.c", "input_record.c", "-lm", "-pthread", "-o", exe]
    subprocess.run(build, cwd=core, check=True, timeout=30)

    def check(case, status, marks=b""):
        if sys.argv[1:] and case not in sys.argv[1:]:
            return
        result = subprocess.run([exe, case], cwd=root, timeout=2, capture_output=True)
        assert result.stderr == marks, (case, result.stderr, marks)
        assert result.returncode == status, (case, result.returncode, status)
        print(case, status, flush=True)

    check("locked", 61, b"f")
    check("queued", 64, b"f")
    check("nested", 62, b"f")
    check("nested-code", 62, b"f")
    check("deadline-listener", 143, b"b")
    for case, minimum in (("stuck-window-close", 0.08), ("late-listener-stuck-sink", 0.20)):
        start = time.monotonic()
        check(case, 42, b"b")
        elapsed = time.monotonic() - start
        if not sys.argv[1:] or case in sys.argv[1:]:
            assert minimum <= elapsed < 1, (case, elapsed)
    check("finish-during-listener", 42, b"bef")
    check("event-outlives-finish", 42, b"b")
    check("emergency", 143, b"f")
    check("stuck-sink", 143, b"f")
    check("owner", 47)
    check("crt", 46)
    start = time.monotonic()
    check("signal", 46)
    elapsed = time.monotonic() - start
    if not sys.argv[1:] or "signal" in sys.argv:
        assert 0.08 <= elapsed < 1, elapsed
        print(f"late signal: {elapsed:.3f}s", flush=True)
    check("gpu-forward", 70, b"relift: tg64_alloc: too many large conversions in one call\n")
    if not sys.argv[1:] or "gpu-forward" in sys.argv:
        recorded = root / "gpu-forward"
        assert recorded.exists() and b"7+2:pad.a=1\n" in recorded.read_bytes(), "GPU failure lost pending recording"
    check("ordinary", 42)
    check("watched", 42)
    if not sys.argv[1:]:
        ordinary = (root / "ordinary").read_bytes()
        watched = (root / "watched").read_bytes()
        assert b"7+2:pad.a=1\n" in ordinary, ordinary
        assert watched == ordinary, (watched, ordinary)
        print("identical recordings:", watched)

    # Exercise Android's return policy on Linux; also cross-compile with the NDK.
    subprocess.run(build + ["-D__ANDROID__"], cwd=core, check=True, timeout=30)
    check("watched", 42)
    check("disabled", 43)
    check("listener", 143)
    if sys.argv[1:]:
        sys.exit(0)
    assert (root / "enabled").read_bytes() == ordinary
    assert (root / "watched").read_bytes() == ordinary
    check("android", 43)
    assert (root / "first").read_bytes() == (root / "second").read_bytes() == ordinary