"""Build and run the returning-main regression in a private directory under Wine."""

import pathlib
import select
import subprocess
import tempfile

tests = pathlib.Path(__file__).resolve().parent
core = tests.parents[1] / "core"
cc = "x86_64-w64-mingw32-gcc"
with tempfile.TemporaryDirectory() as work:
    subprocess.run([cc, "-shared", tests / "detach.c", "-o", "detach.dll"], cwd=work, check=True, timeout=30)
    subprocess.run([
        cc, "-std=c11", "-Os", "-flto=1", "-fwhole-program", "-static",
        "-DWIN32_LEAN_AND_MEAN", "-DRL_STATIC_RUNTIME", "-DRL_BUILDING_RUNTIME",
        "-I", core, "-I", core / "include", tests / "return.c", core / "window.c",
        core / "prefetch.c", core / "finish.c", "-o", "return.exe", "-lwinpthread",
    ], cwd=work, check=True, timeout=30)
    with subprocess.Popen(["wine", "./return.exe"], cwd=work, stdout=subprocess.PIPE, bufsize=0) as child:
        try:
            if not select.select([child.stdout], [], [], 10)[0] or child.stdout.read(1) != b"s":
                raise RuntimeError("fixture did not start")
            output, _ = child.communicate(timeout=2)
            code = child.returncode
            if (code, output) != (42, b"lf"):
                raise RuntimeError(f"exit {code}, output {output!r}")
        finally:
            if child.poll() is None:
                child.kill()
                child.wait(timeout=2)

    subprocess.run([
        cc, "-std=c11", "-Os", "-flto=1", "-fwhole-program", "-static",
        "-DWIN32_LEAN_AND_MEAN", "-DRL_STATIC_RUNTIME", "-DRL_BUILDING_RUNTIME",
        "-I", core, "-I", core / "include", tests / "vm-rollback.c", core / "finish.c",
        "-o", "vm-rollback.exe", "-lwinpthread",
    ], cwd=work, check=True, timeout=30)
    failures = []
    for index, case in enumerate(("release", "unmap", "recommit", "restore", "recover")):
        result = subprocess.run(["wine", "./vm-rollback.exe", str(index)], cwd=work,
                                stdout=subprocess.PIPE, timeout=10)
        expected = (0, b"") if case == "recover" else (70, b"error sink")
        if (result.returncode, result.stdout) != expected:
            failures.append((case, result.returncode, result.stdout))
    if failures:
        raise RuntimeError(f"VM rollback failures: {failures}")
