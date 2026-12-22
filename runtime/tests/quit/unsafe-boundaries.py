"""Linux: inject failures where process finalizers must not run."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

runtime = Path(__file__).resolve().parents[2]
flags = ["clang", "-std=c11", "-D_GNU_SOURCE", "-DRL_BUILDING_RUNTIME", "-DRL_STATIC_RUNTIME",
         "-Wall", "-Wextra", "-Werror", "-Icore", "-Icore/include", "-ffunction-sections", "-Wl,--gc-sections"]


def run(root, name, sources, *args):
    exe = root / name
    subprocess.run(flags + sources + ["-DRL_DEV_RUN", "core/report.c", "core/crash.c", "core/finish.c", "core/window.c", "core/prefetch.c", "-lm", "-pthread", "-o", exe],
                   cwd=runtime, check=True, timeout=30)
    reports = root / (args[0] if args else 'signal')
    reports.mkdir()
    result = subprocess.run([exe, *args], cwd=root, timeout=2, capture_output=True,
                            env={**os.environ, "LC_ALL": "C", "RELIFT_INPUT_SCRIPT": "", "RELIFT_REPORT_DIR": str(reports)})
    files = list(reports.glob('relift-stop-*.txt'))
    assert len(files) == 1, (result, files)
    expected = 'kind: emergency\nsummary: execve failed' if args else 'kind: signal stop\nsummary: relift: GameCube'
    assert expected in files[0].read_text(), files[0].read_text()
    return result


with tempfile.TemporaryDirectory() as directory:
    root = Path(directory)
    cases = sys.argv[1:] or ["rendezvous", "exec-after-remap", "exec-with-remapped-stderr"]
    if "rendezvous" in cases:
        result = run(root, "fault-rendezvous", ["-Iguests/gc", "-Icpus/ppc/include", "-Igpuapi/vk", "-I../gpus/flipperc/include",
                                                "tests/quit/fault-rendezvous.c"])
        assert result.returncode == 70, result
        assert not result.stdout, f"rendezvous executed a sink in the handler: {result.stdout!r}"
        assert result.stderr == b"relift: GameCube copy rendezvous failed\n", result
        print("PASS rendezvous: EBADF exits 70 without running sinks")
    for case in ("exec-after-remap", "exec-with-remapped-stderr"):
        if case in cases:
            guest = root / "guest"
            sentinel = b"unaltered guest bytes\n"
            guest.write_bytes(sentinel)
            result = run(root, "exec-probe", ["-DRL_TEST_EXEC_AFTER_REMAP", "-Iguests/linux", "-Wl,--wrap=execve",
                                              "guests/linux/hostproc_posix.c", "guests/linux/errno.c",
                                              "tests/quit/boundary.c", "core/input_record.c"], case)
            assert result.returncode == 127 and result.stdout == b"E2BIG\n", result
            actual = guest.read_bytes()
            assert actual == sentinel, f"{case} wrote into remapped guest fd: {actual!r}"
            print(f"PASS {case}: E2BIG exits 127 without changing the guest file")
