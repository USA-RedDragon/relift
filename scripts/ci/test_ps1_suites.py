import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib


COMPARE = Path(__file__).resolve().parents[2] / "check/ps1-tests/compare.py"


def png_chunk(tag, payload):
    return struct.pack(">I", len(payload)) + tag + payload + struct.pack(">I", zlib.crc32(tag + payload))


def picture(path, red):
    header = struct.pack(">IIBBBBB", 1024, 512, 8, 2, 0, 0, 0)
    data = (b"\0" + bytes([red, 0, 0]) * 1024) * 512
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + png_chunk(b"IHDR", header)
                     + png_chunk(b"IDAT", zlib.compress(data)) + png_chunk(b"IEND", b""))


class Suites(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.base = Path(tmp.name)
        self.release = self.base / "rel"
        self.out = self.base / "out"
        self.out.mkdir()
        self.expected = self.base / "expected.tsv"

    def exe(self, name):
        exe = self.release / (name + ".exe")
        exe.parent.mkdir(parents=True, exist_ok=True)
        exe.touch()
        return exe.parent

    def result(self, name, text="", status=0, pixel=0):
        stem = name.replace("/", "_")
        (self.out / (stem + ".err")).write_text(text + f"exit {status}\n")
        (self.out / (stem + ".out")).write_text("run: 0 0 0x0\nframes: 600\n")
        (self.out / (stem + ".vram")).write_bytes(struct.pack("<H", pixel) * (1024 * 512))

    def compare(self, expected, *args):
        self.expected.write_text(expected)
        env = dict(os.environ)
        env.pop("PS1_ONLY", None)
        return subprocess.run([sys.executable, "-I", str(COMPARE), str(self.release), str(self.out),
                               str(self.expected), *args], capture_output=True, text=True, env=env)

    def test_mode_capture_is_not_cross_compared(self):
        red = "mdec/frame/frame-15bit"
        black = "mdec/frame/frame-24bit-dma"
        parent = self.exe(red)
        self.exe(black)
        picture(parent / "vram-15bit.png", 255)
        picture(parent / "vram-24bit.png", 0)
        self.result(red, pixel=31)
        self.result(black)
        got = self.compare(f"{red}\tpass\n{black}\tpass\n")
        self.assertEqual(got.returncode, 0, got.stderr + got.stdout)
        self.assertIn("vram-15bit.png ok", got.stdout)
        self.assertIn("vram-24bit.png ok", got.stdout)
        self.assertNotIn("differ", got.stdout)

    def test_tty_regresses_or_promotion_requires_review(self):
        name = "cpu/example/example"
        (self.exe(name) / "psx.log").write_bytes(b"expected\r\n")
        self.result(name, "wrong\n")
        got = self.compare(f"{name}\tpass\n")
        self.assertEqual(got.returncode, 1)
        self.assertIn("REGRESSION", got.stdout)
        self.assertIn("line 1", got.stdout)
        self.result(name, "expected\n")
        got = self.compare(f"{name}\tknown-fail\n")
        self.assertEqual(got.returncode, 1)
        self.assertIn("NEW-PASS", got.stdout)

    def test_captureless_launch_failure_is_not_a_smoke_run(self):
        name = "cpu/example/example"
        self.exe(name)
        self.result(name, status=126)
        got = self.compare(f"{name}\tnocap\n")
        self.assertEqual(got.returncode, 1)
        self.assertIn("NORUN", got.stdout)

    def test_expected_table_cannot_contain_stale_rows(self):
        name = "cpu/example/example"
        self.exe(name)
        self.result(name)
        got = self.compare(f"{name}\tnocap\ncpu/removed\tnocap\n")
        self.assertEqual(got.returncode, 1)
        self.assertIn("STALE", got.stdout)

    def test_each_program_is_selected_in_exactly_one_shard(self):
        paths = [f"unit{idx}/example" for idx in range(7)]
        for name in paths:
            self.exe(name)
            self.result(name)
        expected = "".join(f"{name}\tnocap\n" for name in paths)
        selected = []
        for i in range(1, 4):
            got = self.compare(expected, "--part", f"{i}/3")
            self.assertEqual(got.returncode, 0, got.stderr + got.stdout)
            selected.extend(line.split()[0] for line in got.stdout.splitlines() if line.startswith("unit"))
        self.assertCountEqual(selected, paths)
