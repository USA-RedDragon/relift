"""Fresh-process Vulkan cache checks for authored Orbis fixtures on Linux llvmpipe."""

from concurrent.futures import ThreadPoolExecutor
import hashlib
import os
from pathlib import Path
import re
import select
import shutil
from statistics import median
import subprocess
import sys
import tempfile
import time


CASES = {"Compute": "orbis_compute_one_vulkan", "Graphics": "pm4_gfx10_vulkan_scissored_draw"}
LIMIT = 256 * 1024 * 1024


def run(root, kind, warm=False, native=False, fds=(), **flags):
    name = CASES[kind]
    env = dict(os.environ, RELIFT_TEST_ONE=name, RELIFT_VK_REQUIRE="1", RELIFT_LOG="info",
               MESA_SHADER_CACHE_DISABLE="true", **flags)
    if root is None:
        env.pop("RELIFT_PIPELINE_CACHE", None)
    else:
        env["RELIFT_PIPELINE_CACHE"] = str(root)
    if not native:
        env["TEST_VULKAN_LIBRARY"] = env.get("RELIFT_VULKAN_LIBRARY", "")
        env["RELIFT_VULKAN_LIBRARY"] = str(loader)
    result = subprocess.run([sys.argv[1]], env=env, timeout=90, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, pass_fds=fds, text=True)
    output = result.stdout
    if result.returncode:
        print(output, flush=True)
        result.check_returncode()
    assert f"1 tests, 0 failed (RELIFT_TEST_ONE={name})" in output.splitlines(), output
    assert "core device up on llvmpipe" in output, output
    assert ("restored Vulkan pipeline cache" in output) == warm, output
    if not native:
        initial = [int(n) for n in re.findall(r"INITIAL (\d+)", output)]
        if "REJECT_INITIAL" in flags:
            assert len(initial) == 2 and initial[0] >= 32 and initial[1] == 0, output
        else:
            assert len(initial) == 1 and (initial[0] >= 32 if warm else initial[0] == 0), output
        rows = re.findall(rf"CREATE {kind} (\d+) (-?\d+) (\d+) (\d+) (\d+)", output)
        assert rows and all(int(cache) == ("NO_CACHE" not in flags) and int(rc) == 0
                            for cache, rc, *_ in rows), output
    return output


def one(root):
    files = list(root.glob("vk-*.bin"))
    assert len(files) == 1, "missing Vulkan pipeline cache"
    assert list(root.iterdir()) == files
    return files[0]


def digest(path, body):
    sha = hashlib.sha256(bytes.fromhex(path.stem[3:]))
    sha.update(body)
    return sha.hexdigest().encode()


def valid(path):
    data = path.read_bytes()
    assert 112 <= len(data) <= LIMIT + 80 and data[:8] == b"RLVKC002"
    assert data[16:80] == digest(path, memoryview(data)[80:])
    return data


def race(root):
    root.mkdir()
    ready, tell = os.pipe()
    wait, go = os.pipe()
    with ThreadPoolExecutor(2) as pool:
        try:
            jobs = [pool.submit(run, root, "Compute", fds=(tell, wait), RACE_READY=str(tell),
                                RACE_GO=str(wait), RACE_TAG=str(tag), AUTHORED_BYTES="65536") for tag in (41, 42)]
            for _ in jobs:
                assert select.select([ready], [], [], 45)[0] and os.read(ready, 1) == b"r"
            assert not list(root.iterdir())
            assert os.write(go, b"gg") == 2
            for job in jobs:
                assert "SNAPSHOT 1" in job.result()
        finally:
            for fd in (ready, tell, wait, go):
                os.close(fd)
    data = valid(one(root))
    assert len(data) == 65536 + 80 and data[112:] in (b")" * 65504, b"*" * 65504)
    print("two concurrent writers: complete single replacement")


def focused(base):
    for kind in CASES:
        native = base / (kind + "-native")
        out = run(native, kind, native=True)
        short = "short Vulkan pipeline cache" in out
        if short:
            assert "(20 of 32 bytes)" in out and not list(native.glob("*.bin"))
        else:
            valid(one(native))
            run(native, kind, warm=True, native=True)
        if sys.argv[2] == "red":
            raise AssertionError("persistence unexpectedly available")
        root = base / kind
        out = run(root, kind)
        if short:
            assert "verified driver cache header: reported=20 written=32" in out
        path = one(root)
        data = valid(path)
        run(root, kind, warm=True)
        disabled = base / (kind + "-disabled")
        run(disabled, kind, NO_CACHE="1")
        assert not list(disabled.glob("*.bin"))
        run(root, kind, REJECT_INITIAL="1")
        print(kind, "native short", short, "correctness: empty, restored, null, rejected; payload", len(data) - 80)
    assert "default cache verified" in run(None, "Compute", CHECK_DEFAULT="1")
    for index in (0, 7, 8, 12, 16, 80, 84, 88, 92, 96, 111):
        bad = bytearray(data)
        bad[index] ^= 1
        if index >= 80:
            bad[16:80] = digest(path, bad[80:])
        path.write_bytes(bad)
        with path.open("rb") as old:
            run(root, "Graphics")
            assert old.read() == bad and valid(path) != bad
    for bad in (data[:111], data + b"x", b"", data[:16] + hashlib.sha256(data[80:]).hexdigest().encode() + data[80:]):
        path.write_bytes(bad)
        run(root, "Graphics")
        assert valid(path) != bad
    with path.open("r+b") as sparse:
        sparse.truncate(LIMIT + 81)
    run(root, "Graphics")
    valid(path)
    path.unlink()
    out = run(root, "Graphics", AUTHORED_BYTES=str(LIMIT + 1))
    assert out.count(f"QUERY {LIMIT + 1}") == 1 and not path.exists()
    assert out.count("Vulkan pipeline cache size refused") == 1
    os.mkfifo(path)
    run(root, "Graphics")
    valid(path)
    path.write_bytes(b"broken")
    root.chmod(0o500)
    try:
        out = run(root, "Graphics", AUTHORED_BYTES="32")
        assert out.count("QUERY 32") == 1 and "[relift error" not in out
        assert path.read_bytes() == b"broken"
        path.write_bytes(data)
        run(root, "Graphics", warm=True)
    finally:
        root.chmod(0o700)
    assert one(root) == path
    print("default directory, version, driver, ABI, checksum, native header, UUID, size, FIFO, read-only and old reader passed")
    race(base / "race")


def checkpoint(base):
    out = run(base / "fork", "Graphics", FORK_LOCKED="1", CHECK_WRITER="1", AUTHORED_BYTES="32")
    assert out.count("FORK_LOCKED exit=43") == 1 and out.count("DRAIN ") == 1, out
    valid(one(base / "fork"))
    print("fork while notification lock held: child exited 43, parent drained")
    out = run(base / "burst", "Graphics", CHECK_WRITER="1", AUTHORED_BYTES="64", BURST="1")
    assert re.findall(r"SNAPSHOT (\d+)", out) == ["1", "2"], out
    assert valid(one(base / "burst"))[112:] == bytes([2]) * 32
    print("1024 notifications during blocked save: two generations drained")
    for size in (32, 64 * 1024 * 1024, LIMIT):
        samples = []
        for trial in range(3):
            root = base / f"{size}-{trial}"
            start = time.monotonic_ns()
            out = run(root, "Graphics", CHECK_WRITER="1", AUTHORED_BYTES=str(size), BURST="1")
            elapsed = time.monotonic_ns() - start
            assert "OFF_THREAD" in out and len(valid(one(root))) == size + 80
            [(thread, wall)] = re.findall(r"NOTIFY (\d+) (\d+)", out)
            assert re.findall(r"SNAPSHOT (\d+)", out) == ["1", "2"], out
            [(caller, process, drain)] = re.findall(r"DRAIN (\d+) (\d+) (\d+)", out)
            assert int(drain) > 0
            print("exit drain bytes, trial, caller CPU, process CPU, estimated wait, wall ns", size, trial,
                  caller, process, max(0, int(drain) - int(caller)), drain)
            samples.append(int(wall))
            print("checkpoint bytes, trial, caller CPU, caller wall, launch through drain ns", size, trial, thread, wall, elapsed)
            shutil.rmtree(root)
        print("median notify wall ns", size, median(samples))
        assert 0 < median(samples) < 33_000_000


def paired(base):
    for kind in CASES:
        seed = base / (kind + "-seed")
        run(seed, kind)
        size = len(valid(one(seed))) - 80
        gains = []
        print("first creation ns: kind pair warm thread_cpu process_cpu estimated_wait wall")
        for pair in range(12):
            arms = {}
            for warm in (False, True) if pair % 2 == 0 else (True, False):
                root = base / f"{kind}-{pair}-{warm}"
                if warm:
                    shutil.copytree(seed, root)
                out = run(root, kind, warm)
                first = re.search(rf"CREATE {kind} 1 0 (\d+) (\d+) (\d+)", out)
                thread, process, wall = map(int, first.groups())
                assert min(thread, process, wall) > 0
                print(kind, pair, warm, thread, process, max(0, wall - thread), wall, flush=True)
                arms[warm] = (thread, process)
                shutil.rmtree(root)
            gains.append(tuple(1 - w / c for c, w in zip(arms[False], arms[True])))
        medians = tuple(map(median, zip(*gains)))
        wins = sum(min(row) > 0 for row in gains)
        decision = "benefit" if size > 32 and min(medians) >= 0.1 and wins >= 10 else "no demonstrated gain"
        print(kind, "payload", size, "paired CPU reductions", medians, "joint wins", wins, decision)


with tempfile.TemporaryDirectory() as tmp:
    base = Path(tmp)
    loader = base / "loader.so"
    if sys.argv[2] != "red":
        source = Path(__file__).with_suffix("") / "loader.c"
        subprocess.run(["cc", "-shared", "-fPIC", "-Wall", "-Wextra", "-Werror", str(source), "-ldl", "-o", str(loader)], check=True)
    {"red": focused, "focused": focused, "checkpoint": checkpoint, "paired": paired}[sys.argv[2]](base)
