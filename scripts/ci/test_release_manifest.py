"""Tests for release_manifest.py: tags, assets, sizes, hashes and the ABI fields."""
import hashlib
import json
import os
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import release_manifest as rm

HEADER = "/* x */\n#define RL_ABI_VERSION 20u\n#define OTHER 3\n"


def write(d, name, data):
    p = Path(d) / name
    p.write_bytes(data)
    return p


class Tags(unittest.TestCase):
    def test_cli(self):
        self.assertEqual(rm.parse_tag("cli-v0.1.0"), ("cli", None, "0.1.0"))
        self.assertEqual(rm.parse_tag("cli-v1.2.3-rc.1"), ("cli", None, "1.2.3-rc.1"))

    def test_runtime(self):
        self.assertEqual(rm.parse_tag("runtime-gb-v0.2.0"), ("runtime", "gb", "0.2.0"))

    def test_toolchain(self):
        self.assertEqual(rm.parse_tag("toolchain-llvm-wasm-22.1.8-r1"),
                         ("toolchain", None, "22.1.8-r1"))
        self.assertEqual(rm.parse_tag("toolchain-llvm-wasm-22.1.8-r12"),
                         ("toolchain", None, "22.1.8-r12"))

    def test_toolchain_rejects(self):
        for bad in ["toolchain-llvm-wasm-22.1.8", "toolchain-llvm-wasm-22.1.8-r0",
                    "toolchain-llvm-wasm-22.1.8-r01", "toolchain-llvm-wasm-22.1.8-rc.1-r1",
                    "toolchain-llvm-wasm-22.1-r1", "toolchain-llvm-wasm-v22.1.8-r1",
                    "toolchain-llvm-22.1.8-r1", "toolchain-llvm-wasm-22.1.8-r1/../x"]:
            with self.assertRaises(ValueError, msg=bad):
                rm.parse_tag(bad)

    def test_rejects(self):
        for bad in ["v1.0.0", "cli-1.0.0", "cli-v1.0", "runtime-v1.0.0", "runtime-gb-1.0.0",
                    "runtime-GB-v1.0.0", "launcher-v1.0.0", "cli-v1.0.0/../x", "cli-v01.0.0"]:
            with self.assertRaises(ValueError, msg=bad):
                rm.parse_tag(bad)


class Abi(unittest.TestCase):
    def test_reads_the_define(self):
        self.assertEqual(rm.abi_version(HEADER), 20)

    def test_missing_or_ambiguous(self):
        with self.assertRaises(ValueError):
            rm.abi_version("nothing")
        with self.assertRaises(ValueError):
            rm.abi_version(HEADER + "#define RL_ABI_VERSION 21u\n")


class Build(unittest.TestCase):
    def test_cli_manifest(self):
        with tempfile.TemporaryDirectory() as d:
            exes = {"relift-linux-x64": b"a", "relift-windows-x64.exe": b"bb"}
            for n, b in exes.items():
                write(d, n, b)
            write(d, "SHA256SUMS", b"ignored")
            m = rm.build("cli-v0.1.0", d, 20)
        self.assertEqual(m["schema"], 1)
        self.assertEqual(m["component"], "cli")
        self.assertEqual(m["version"], "0.1.0")
        self.assertEqual(m["abi"], 20)
        self.assertEqual(m["requires"], {"abi": {"min": 20, "max": 20}})
        names = [a["name"] for a in m["assets"]]
        self.assertEqual(names, ["relift-linux-x64", "relift-windows-x64.exe"])
        a = m["assets"][1]
        self.assertEqual(a["size"], 2)
        self.assertEqual(a["sha256"], hashlib.sha256(b"bb").hexdigest())
        self.assertEqual(a["host"], "windows-x64")
        self.assertNotIn("guest", m)

    def test_runtime_manifest_has_one_asset_and_its_targets(self):
        with tempfile.TemporaryDirectory() as d:
            write(d, "runtime-gb.tar.zst", b"zzz")
            m = rm.build("runtime-gb-v0.3.0-rc.1", d, 20, ["linux-x64", "android-arm64"])
        self.assertEqual(m["component"], "runtime")
        self.assertEqual(m["guest"], "gb")
        self.assertEqual(m["version"], "0.3.0-rc.1")
        self.assertEqual(m["targets"], ["android-arm64", "linux-x64"])
        self.assertEqual([a["name"] for a in m["assets"]], ["runtime-gb.tar.zst"])

    def test_runtime_may_carry_a_wasm32_pack_marked_by_its_target(self):
        with tempfile.TemporaryDirectory() as d:
            write(d, "runtime-gb.tar.zst", b"zzz")
            write(d, "runtime-gb-wasm32.tar.zst", b"www")
            m = rm.build("runtime-gb-v0.3.0", d, 20, ["linux-x64"])
        self.assertEqual([a["name"] for a in m["assets"]], ["runtime-gb-wasm32.tar.zst", "runtime-gb.tar.zst"])
        by = {a["name"]: a for a in m["assets"]}
        self.assertEqual(by["runtime-gb-wasm32.tar.zst"]["target"], "wasm32-wasip1")
        self.assertNotIn("target", by["runtime-gb.tar.zst"])
        self.assertEqual(m["targets"], ["linux-x64"])

    def test_a_wasm32_pack_of_another_guest_is_refused(self):
        with tempfile.TemporaryDirectory() as d:
            write(d, "runtime-gb.tar.zst", b"zzz")
            write(d, "runtime-gba-wasm32.tar.zst", b"www")
            with self.assertRaises(ValueError):
                rm.build("runtime-gb-v0.3.0", d, 20, ["linux-x64"])

    def test_runtime_refuses_per_host_copies_and_missing_targets(self):
        with tempfile.TemporaryDirectory() as d:
            write(d, "runtime-gb.tar.zst", b"z")
            write(d, "runtime-gb-linux-x64.tar.zst", b"z")
            with self.assertRaises(ValueError):
                rm.build("runtime-gb-v1.0.0", d, 20, ["linux-x64"])
        with tempfile.TemporaryDirectory() as d:
            write(d, "runtime-gb.tar.zst", b"z")
            with self.assertRaises(ValueError):
                rm.build("runtime-gb-v1.0.0", d, 20, [])
            with self.assertRaises(ValueError):
                rm.build("runtime-gb-v1.0.0", d, 20, ["plan9-x64"])

    def test_toolchain_manifest_has_one_asset_and_no_abi(self):
        with tempfile.TemporaryDirectory() as d:
            write(d, "relift-llvm-wasm-22.1.8-r1.tar.zst", b"zz")
            m = rm.build("toolchain-llvm-wasm-22.1.8-r1", d, None)
        self.assertEqual(m["component"], "toolchain")
        self.assertEqual(m["version"], "22.1.8-r1")
        self.assertEqual([a["name"] for a in m["assets"]], ["relift-llvm-wasm-22.1.8-r1.tar.zst"])
        self.assertEqual(m["assets"][0]["sha256"], hashlib.sha256(b"zz").hexdigest())
        for key in ("abi", "requires", "guest", "targets"):
            self.assertNotIn(key, m)

    def test_toolchain_refuses_another_archive_name_or_extra_files(self):
        with tempfile.TemporaryDirectory() as d:
            write(d, "relift-llvm-wasm-22.1.7-r1.tar.zst", b"z")
            with self.assertRaises(ValueError):
                rm.build("toolchain-llvm-wasm-22.1.8-r1", d, None)
        with tempfile.TemporaryDirectory() as d:
            write(d, "relift-llvm-wasm-22.1.8-r1.tar.zst", b"z")
            write(d, "extra.txt", b"z")
            with self.assertRaises(ValueError):
                rm.build("toolchain-llvm-wasm-22.1.8-r1", d, None)

    def test_toolchain_main_needs_no_abi_header(self):
        with tempfile.TemporaryDirectory() as d:
            write(d, "relift-llvm-wasm-22.1.8-r1.tar.zst", b"hello")
            self.assertEqual(rm.main(["--tag", "toolchain-llvm-wasm-22.1.8-r1", "--dir", d]), 0)
            self.assertIn("relift-llvm-wasm-22.1.8-r1.tar.zst", (Path(d) / "SHA256SUMS").read_text())

    def test_cli_still_needs_an_abi_header(self):
        with tempfile.TemporaryDirectory() as d:
            write(d, "relift-linux-x64", b"a")
            with self.assertRaises(SystemExit):
                rm.main(["--tag", "cli-v0.1.0", "--dir", d])

    def test_cli_needs_all_six_hosts_when_asked(self):
        with tempfile.TemporaryDirectory() as d:
            write(d, "relift-linux-x64", b"a")
            with self.assertRaises(ValueError):
                rm.build("cli-v0.1.0", d, 20, require_all=True)

    def test_empty_asset_refused(self):
        with tempfile.TemporaryDirectory() as d:
            write(d, "relift-linux-x64", b"")
            with self.assertRaises(ValueError):
                rm.build("cli-v0.1.0", d, 20)

    def test_main_writes_manifest_and_sums_and_both_agree(self):
        with tempfile.TemporaryDirectory() as d:
            h = write(d, "abi.h", HEADER.encode())
            out = Path(d) / "out"
            out.mkdir()
            write(out, "runtime-gb.tar.zst", b"hello")
            rc = rm.main(["--tag", "runtime-gb-v0.1.0", "--dir", str(out), "--abi-header", str(h),
                          "--target", "linux-x64", "--target", "macos-arm64"])
            self.assertEqual(rc, 0)
            m = json.loads((out / "manifest.json").read_text())
            sums = (out / "SHA256SUMS").read_text()
        digest = hashlib.sha256(b"hello").hexdigest()
        self.assertEqual(m["assets"][0]["sha256"], digest)
        self.assertEqual(sums, f"{digest}  runtime-gb.tar.zst\n")


class Urls(unittest.TestCase):
    GH = "https://github.com/USA-RedDragon/relift/releases/download"

    def test_github_first_then_the_mirror(self):
        with tempfile.TemporaryDirectory() as d:
            write(d, "runtime-gb.tar.zst", b"zzz")
            m = rm.build("runtime-gb-v0.1.0", d, 20, ["linux-x64"],
                         github_base=self.GH, mirror_base="https://r2.example/relift/")
        self.assertEqual(m["assets"][0]["urls"], [
            f"{self.GH}/runtime-gb-v0.1.0/runtime-gb.tar.zst",
            "https://r2.example/relift/runtime-gb-v0.1.0/runtime-gb.tar.zst"])

    def test_no_mirror_means_github_only_and_no_base_means_no_urls(self):
        with tempfile.TemporaryDirectory() as d:
            write(d, "runtime-gb.tar.zst", b"zzz")
            m = rm.build("runtime-gb-v0.1.0", d, 20, ["linux-x64"], github_base=self.GH)
            self.assertEqual(len(m["assets"][0]["urls"]), 1)
            m = rm.build("runtime-gb-v0.1.0", d, 20, ["linux-x64"])
            self.assertNotIn("urls", m["assets"][0])

    def test_mirror_must_be_https(self):
        with tempfile.TemporaryDirectory() as d:
            write(d, "runtime-gb.tar.zst", b"zzz")
            for bad in ["http://r2.example", "file:///x", "r2.example", "https://a b"]:
                with self.assertRaises(ValueError, msg=bad):
                    rm.build("runtime-gb-v0.1.0", d, 20, ["linux-x64"],
                             github_base=self.GH, mirror_base=bad)


if __name__ == "__main__":
    unittest.main()
