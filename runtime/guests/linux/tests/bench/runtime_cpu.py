#!/usr/bin/env python3
"""Build/run own-source Linux runtime microbenchmarks, without Cargo or GPU.

Run through build-slot.sh. --check adds a deterministic TLS-access regression
contract; default runs uninstrumented CPU-time benchmarks and semantic tests.
"""
import argparse
from pathlib import Path
import shlex
import subprocess


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", required=True, type=Path)
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    runtime = Path(__file__).resolve().parents[4]
    build = args.build_dir.resolve()
    binary = build / "linux_tests"
    make = ["make", "-s", "-C", str(runtime), "-j2", f"BUILD={build}", str(binary)]
    subprocess.run(make, check=True)
    commands = subprocess.check_output(make[:1] + ["-Bn"] + make[1:], text=True)
    compile_cmd = None
    link_cmd = None
    for line in commands.splitlines():
        if " -c guests/linux/tests/test_linux.c " in line:
            compile_cmd = shlex.split(line)
        if f" -o {binary} " in line:
            link_cmd = shlex.split(line)
    if compile_cmd is None or link_cmd is None:
        raise RuntimeError("could not identify the Linux test compile/link commands")
    original = str(build / "obj/guests/linux/tests/test_linux.o")
    name = "runtime_cpu_check" if args.check else "runtime_cpu_bench"
    obj = str(build / (name + ".o"))
    compile_cmd[compile_cmd.index("guests/linux/tests/test_linux.c")] = str(Path(__file__).with_suffix(".c"))
    compile_cmd[compile_cmd.index("-o") + 1] = obj
    link_cmd[link_cmd.index(original)] = obj
    link_cmd[link_cmd.index("-o") + 1] = str(build / name)
    if args.check:
        compile_cmd.append("-DRL_TEST_THREAD_READS")
        link_cmd.append("-Wl,--wrap=rl_thread_current")
    subprocess.run(compile_cmd, cwd=runtime, check=True)
    subprocess.run(link_cmd, cwd=runtime, check=True)
    filters = ["signal_scans"] if args.check else ["runtime_cpu_baseline", "signal_scans_cover"]
    result = subprocess.run([str(build / name), *filters], check=False, text=True,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    print(result.stdout, end="")
    result.check_returncode()
    expected = ["signal_scans_cover_every_slot_and_keep_mask_and_priority_rules",
                "signal_scans_read_the_current_thread_once" if args.check else "runtime_cpu_baseline"]
    for test in expected:
        if f"ok   {test} (" not in result.stdout:
            raise RuntimeError(f"expected test did not pass: {test}")
    if "2 tests, 0 failed" not in result.stdout.splitlines():
        raise RuntimeError("unexpected test count")


if __name__ == "__main__":
    main()
