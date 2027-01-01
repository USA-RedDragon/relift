"""Tests for release_manifest.py: tags, assets, sizes, hashes and the ABI fields."""
import hashlib
import json
import os
import subprocess
import sys
import tarfile
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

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
        self.assertEqual(rm.parse_tag("toolchain-llvm-wasm-v0.0.0"),
                         ("toolchain", None, "0.0.0"))
        self.assertEqual(rm.parse_tag("toolchain-llvm-wasm-v1.2.3-rc.1"),
                         ("toolchain", None, "1.2.3-rc.1"))

    def test_toolchain_rejects(self):
        for bad in ["toolchain-llvm-wasm-22.1.8-r1", "toolchain-llvm-wasm-v01.2.3",
                    "toolchain-llvm-wasm-22.1.8", "toolchain-llvm-wasm-22.1.8-r0",
                    "toolchain-llvm-wasm-22.1.8-r01", "toolchain-llvm-wasm-22.1.8-rc.1-r1",
                    "toolchain-llvm-wasm-22.1-r1", "toolchain-llvm-wasm-v1.2",
                    "toolchain-llvm-22.1.8-r1", "toolchain-llvm-wasm-22.1.8-r1/../x"]:
            with self.assertRaises(ValueError, msg=bad):
                rm.parse_tag(bad)

    def test_rejects(self):
        for bad in ["v1.0.0", "cli-1.0.0", "cli-v1.0", "runtime-v1.0.0", "runtime-gb-1.0.0",
                    "runtime-GB-v1.0.0", "launcher-v1.0.0", "cli-v1.0.0/../x", "cli-v01.0.0"]:
            with self.assertRaises(ValueError, msg=bad):
                rm.parse_tag(bad)


class NativeInputs(unittest.TestCase):
    def test_profdata_pack_verifies_the_input_before_extracting_the_pair(self):
        with tempfile.TemporaryDirectory() as d:
            source = Path(d) / "LLVM-21.1.8-Linux-X64.tar.xz"
            fixture = write(d, "fixture", b"profiler fixture")
            root = "LLVM-21.1.8-Linux-X64"
            runtime = "lib/clang/21/lib/x86_64-unknown-linux-gnu/libclang_rt.profile.a"
            with tarfile.open(source, "w:xz") as archive:
                archive.add(fixture, arcname=f"{root}/bin/llvm-profdata")
                archive.add(fixture, arcname=f"{root}/{runtime}")
            pins = {"linux-x64": {"sha256": "0" * 64, "size": source.stat().st_size,
                                  "url": f"https://example.invalid/{source.name}"}}
            staged = Path(d) / "stage"
            staged.mkdir()
            with patch.object(rm, "native_pins", return_value=pins):
                with self.assertRaisesRegex(ValueError, "upstream.*digest"):
                    rm.pack_profdata(source, staged)
                self.assertFalse(list(staged.iterdir()))
                pins["linux-x64"]["sha256"] = hashlib.sha256(source.read_bytes()).hexdigest()
                rm.pack_profdata(source, staged)
            with tarfile.open(staged / "profdata-linux-x64.tar.gz", "r:gz") as archive:
                self.assertEqual(archive.getnames(), ["llvm-profdata", "libclang_rt.profile.a"])
                for member in archive.getmembers():
                    self.assertTrue(member.isfile())
                    self.assertEqual(archive.extractfile(member).read(), fixture.read_bytes())

    def test_profdata_release_rejects_unpinned_hosts_and_versions(self):
        tag = "toolchain-profdata-v21.1.8"
        with tempfile.TemporaryDirectory() as d:
            hosts = {"linux-x64", "linux-arm64", "macos-arm64", "windows-x64", "windows-arm64"}
            for host in hosts:
                suffix = ".exe" if host.startswith("windows-") else ""
                if host == "linux-x64":
                    continue
                write(d, f"profdata-{host}{suffix}", b"fixture profiler")
            write(d, "profdata-LICENSE.txt", b"fixture license")
            origins = dict(github_base="https://github.com/USA-RedDragon/relift/releases/download",
                           mirror_base="https://mirror.invalid")
            pack = Path(d) / "profdata-linux-x64.tar.gz"
            def bundle(names):
                with tarfile.open(pack, "w:gz") as archive:
                    for name in names:
                        fixture = write(d, "fixture", b"fixture bytes")
                        archive.add(fixture, arcname=name)
                        fixture.unlink()

            for names in [("llvm-profdata",), ("llvm-profdata", "../libclang_rt.profile.a"),
                          ("llvm-profdata", "libclang_rt.profile.a", "libclang_rt.profile.a")]:
                bundle(names)
                with self.assertRaisesRegex(ValueError, "profdata.*archive"):
                    rm.build(tag, d, 20, **origins)
            bundle(("llvm-profdata", "libclang_rt.profile.a"))
            self.assertEqual({a["host"] for a in rm.build(tag, d, 20, **origins)["assets"]}, hosts)
            with self.assertRaisesRegex(ValueError, "version"):
                rm.build("toolchain-profdata-v21.1.9", d, 20, **origins)
            write(d, "profdata-macos-x64", b"not a publisher binary")
            with self.assertRaisesRegex(ValueError, "No upstream pin for profdata on macos-x64"):
                rm.build(tag, d, 20, **origins)

    def test_ninja_macos_hosts_resolve_to_one_universal_input(self):
        pins = rm.native_pins("ninja")
        universal = {
            "url": "https://github.com/ninja-build/ninja/releases/download/v1.13.2/ninja-mac.zip",
            "sha256": "c99048673aa765960a99cf10c6ddb9f1fad506099ff0a0e137ad8960a88f321b",
        }
        for host in ("macos-arm64", "macos-x64"):
            with self.subTest(host=host):
                self.assertEqual(pins[host], universal)


class Abi(unittest.TestCase):
    def test_reads_the_define(self):
        self.assertEqual(rm.abi_version(HEADER), 20)

    def test_missing_or_ambiguous(self):
        with self.assertRaises(ValueError):
            rm.abi_version("nothing")
        with self.assertRaises(ValueError):
            rm.abi_version(HEADER + "#define RL_ABI_VERSION 21u\n")


class Build(unittest.TestCase):
    def test_wasi_cli_has_an_independent_tag_and_target(self):
        with tempfile.TemporaryDirectory() as d:
            wasm = b'\x00asm\x01\x00\x00\x00'
            write(d, 'relift-wasm32-wasip1.wasm', wasm)
            write(d, 'relift-cli-LICENSE.txt', b'fixture notices')
            tag = 'cli-wasi-v2.3.4'
            base = 'https://github.com/USA-RedDragon/relift/releases/download'
            mirror = 'https://mirror.invalid'
            manifest = rm.build(tag, d, 20, github_base=base, mirror_base=mirror)
            self.assertEqual((manifest['component'], manifest['version'], manifest['abi']), ('cli-wasi', '2.3.4', 20))
            asset, = manifest['assets']
            self.assertEqual((asset['target'], asset.get('host')), ('wasm32-wasip1', None))
            self.assertEqual(asset['sha256'], hashlib.sha256(wasm).hexdigest())
            self.assertEqual(asset['urls'], [f'{origin}/{tag}/{asset["name"]}' for origin in (base, mirror)])
            notice, = manifest['sidecars']
            self.assertEqual(notice['name'], 'relift-cli-LICENSE.txt')
            self.assertIn(notice['sha256'].encode(), rm.metadata(manifest)['SHA256SUMS'])
            with self.assertRaises(ValueError):
                rm.build('cli-v2.3.4', d, 20)
            write(d, 'relift-wasm32-wasip1.wasm', b'not Wasm')
            with self.assertRaisesRegex(ValueError, 'Wasm'):
                rm.build(tag, d, 20)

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

    def test_native_tools_bind_asset_and_notice_to_both_sources(self):
        for tool, name in [("zig", "zig-linux-x64.tar.zst"), ("ninja", "ninja-linux-x64")]:
            with self.subTest(tool=tool), tempfile.TemporaryDirectory() as d:
                tag = f"toolchain-{tool}-v7.8.9"
                bases = dict(github_base="https://github.example/download", mirror_base="https://mirror.example")
                notice = f"{tool}-LICENSE.txt"
                write(d, name, b"asset")
                with self.assertRaises(ValueError):
                    rm.build(tag, d, None, **bases)
                write(d, notice, b"notice")
                hosts = set(rm.CLI_HOSTS)
                for host in hosts - {"linux-x64"}:
                    suffix = ".tar.zst" if tool == "zig" else ".exe" if host.startswith("windows-") else ""
                    write(d, f"{tool}-{host}{suffix}", b"fixture asset")
                with self.assertRaises(ValueError):
                    rm.build(tag, d, None, github_base=bases["github_base"])
                manifest = rm.build(tag, d, None, **bases)
                self.assertEqual(manifest["version"], "7.8.9")
                self.assertEqual(manifest["component"], "toolchain")
                self.assertEqual({asset["host"] for asset in manifest["assets"]}, hosts)
                self.assertEqual([asset["name"] for asset in manifest["sidecars"]], [notice])
                for asset in manifest["assets"] + manifest["sidecars"]:
                    self.assertEqual(asset["urls"], [f"{base}/{tag}/{asset['name']}" for base in bases.values()])
                    self.assertEqual(asset["sha256"], hashlib.sha256((Path(d) / asset["name"]).read_bytes()).hexdigest())
                write(d, f"{tool}-android-arm64", b"not supported")
                with self.assertRaises(ValueError):
                    rm.build(tag, d, None, **bases)

    def test_zig_manifest_covers_each_pinned_host(self):
        hosts = ("linux-x64", "linux-arm64", "macos-x64", "macos-arm64",
                 "windows-x64", "windows-arm64")
        tag = "toolchain-zig-v0.17.1"
        bases = dict(github_base="https://github.example/download", mirror_base="https://mirror.example")
        with tempfile.TemporaryDirectory() as d:
            write(d, "zig-LICENSE.txt", b"fixture notices")
            for host in hosts:
                write(d, f"zig-{host}.tar.zst", host.encode())
            manifest = rm.build(tag, d, None, **bases)
            self.assertEqual(set(hosts), {asset["host"] for asset in manifest["assets"]})
            for asset in manifest["assets"]:
                host = asset["host"]
                self.assertEqual(asset["sha256"], hashlib.sha256(host.encode()).hexdigest())
                self.assertEqual(asset["urls"], [f"{url}/{tag}/zig-{host}.tar.zst" for url in bases.values()])

    def test_ninja_manifest_refuses_an_asset_without_an_upstream_pin(self):
        with tempfile.TemporaryDirectory() as d:
            write(d, "ninja-LICENSE.txt", b"fixture notices")
            write(d, "ninja-linux-x64", b"fixture binary")
            write(d, "ninja-android-arm64", b"unpinned fixture binary")
            with self.assertRaisesRegex(ValueError, "No upstream pin for ninja on android-arm64"):
                rm.build("toolchain-ninja-v1.13.2", d, None,
                         github_base="https://github.example/download", mirror_base="https://mirror.example")

    def test_appimagetool_manifest_rejects_unreviewed_version_or_bytes(self):
        with tempfile.TemporaryDirectory() as d:
            args = dict(github_base="https://github.example/download", mirror_base="https://mirror.example")
            write(d, "appimagetool-LICENSE.txt", b"fixture notices")
            for host in ("linux-x64", "linux-arm64"):
                write(d, f"appimagetool-{host}.AppImage", host.encode())
            with self.assertRaisesRegex(ValueError, "No upstream pin for appimagetool version 1.9.2"):
                rm.build("toolchain-appimagetool-v1.9.2", d, None, **args)
            with self.assertRaisesRegex(ValueError, "appimagetool.*pinned SHA-256"):
                rm.build("toolchain-appimagetool-v1.9.1", d, None, **args)

    def test_appimagetool_manifest_only_admits_pinned_linux_assets(self):
        with tempfile.TemporaryDirectory() as d:
            tag = "toolchain-appimagetool-v1.9.1"
            args = dict(github_base="https://github.example/download", mirror_base="https://mirror.example")
            write(d, "appimagetool-LICENSE.txt", b"fixture notices")
            hosts = {"linux-x64", "linux-arm64"}
            for host in hosts:
                write(d, f"appimagetool-{host}.AppImage", host.encode())
            fixture_pins = {host: {"sha256": hashlib.sha256(host.encode()).hexdigest()} for host in hosts}
            with patch.object(rm, "native_pins", return_value=fixture_pins):
                manifest = rm.build(tag, d, None, **args)
            self.assertEqual({asset["host"] for asset in manifest["assets"]}, hosts)
            for asset in manifest["assets"]:
                host = asset["host"]
                name = f"appimagetool-{host}.AppImage"
                self.assertEqual(asset["name"], name)
                self.assertEqual(asset["sha256"], hashlib.sha256(host.encode()).hexdigest())
                self.assertEqual(asset["urls"], [f"{url}/{tag}/{name}" for url in args.values()])
            write(d, "appimagetool-macos-arm64.AppImage", b"unpinned fixture AppImage")
            with self.assertRaisesRegex(ValueError, "No upstream pin for appimagetool on macos-arm64"):
                rm.build(tag, d, None, **args)

    def test_nasm_manifest_pins_three_host_binaries_and_license(self):
        with tempfile.TemporaryDirectory() as d:
            binaries = ["nasm-linux-x64", "nasm-macos-x64", "nasm-windows-x64.exe"]
            for name in [*binaries, "nasm-LICENSE.txt"]:
                write(d, name, name.encode())
            kwargs = dict(github_base="https://github.example/download", mirror_base="https://mirror.example")
            release = "toolchain-nasm-v1.0.0"
            m = rm.build(release, d, None, **kwargs)
            self.assertEqual(m["component"], "toolchain")
            self.assertEqual(m["version"], "1.0.0")
            self.assertEqual([asset["name"] for asset in m["assets"]], binaries)
            self.assertEqual([asset["host"] for asset in m["assets"]], ["linux-x64", "macos-x64", "windows-x64"])
            for asset in m["assets"] + m["sidecars"]:
                name = asset["name"]
                self.assertEqual(asset["sha256"], hashlib.sha256(name.encode()).hexdigest())
                self.assertEqual(asset["urls"], [f"https://github.example/download/{release}/{name}", f"https://mirror.example/{release}/{name}"])
            self.assertEqual([asset["name"] for asset in m["sidecars"]], ["nasm-LICENSE.txt"])
            (Path(d) / binaries[-1]).unlink()
            with self.assertRaises(ValueError):
                rm.build(release, d, None, **kwargs)

    def test_toolchain_manifest_has_one_asset_and_no_abi(self):
        with tempfile.TemporaryDirectory() as d:
            write(d, "relift-llvm-wasm-0.0.0.tar.zst", b"zz")
            m = rm.build("toolchain-llvm-wasm-v0.0.0", d, None, upstream=("22.1.8", 1))
        self.assertEqual(m["component"], "toolchain")
        self.assertEqual(m["version"], "0.0.0")
        self.assertEqual([a["name"] for a in m["assets"]], ["relift-llvm-wasm-0.0.0.tar.zst"])
        self.assertEqual(m["assets"][0]["sha256"], hashlib.sha256(b"zz").hexdigest())
        for key in ("abi", "requires", "guest", "targets"):
            self.assertNotIn(key, m)

    def test_toolchain_refuses_another_archive_name_or_extra_files(self):
        with tempfile.TemporaryDirectory() as d:
            write(d, "relift-llvm-wasm-0.0.1.tar.zst", b"z")
            with self.assertRaises(ValueError):
                rm.build("toolchain-llvm-wasm-v0.0.0", d, None, upstream=("22.1.8", 1))
        with tempfile.TemporaryDirectory() as d:
            write(d, "relift-llvm-wasm-0.0.0.tar.zst", b"z")
            write(d, "extra.txt", b"z")
            with self.assertRaises(ValueError):
                rm.build("toolchain-llvm-wasm-v0.0.0", d, None, upstream=("22.1.8", 1))

    def test_toolchain_main_needs_no_abi_header(self):
        with tempfile.TemporaryDirectory() as d:
            write(d, "relift-llvm-wasm-0.0.0.tar.zst", b"hello")
            self.assertEqual(rm.main(["--tag", "toolchain-llvm-wasm-v0.0.0", "--dir", d,
                              "--llvm-version", "22.1.8", "--llvm-revision", "1"]), 0)
            self.assertIn("relift-llvm-wasm-0.0.0.tar.zst", (Path(d) / "SHA256SUMS").read_text())

    def test_toolchain_release_version_is_independent_of_llvm(self):
        with tempfile.TemporaryDirectory() as d:
            write(d, "relift-llvm-wasm-0.0.0.tar.zst", b"hello")
            rc = rm.main(["--tag", "toolchain-llvm-wasm-v0.0.0", "--dir", d,
                          "--llvm-version", "22.1.8", "--llvm-revision", "1"])
            self.assertEqual(rc, 0)
            manifest = json.loads((Path(d) / "manifest.json").read_bytes())
            self.assertEqual(manifest["version"], "0.0.0")
            self.assertEqual(manifest["upstream"], {"llvm": "22.1.8", "revision": 1})
            self.assertEqual(manifest["assets"][0]["name"], "relift-llvm-wasm-0.0.0.tar.zst")
            self.assertNotIn("abi", manifest)

    def test_toolchain_requires_real_upstream_version_and_revision(self):
        with tempfile.TemporaryDirectory() as d:
            write(d, "relift-llvm-wasm-0.0.0.tar.zst", b"hello")
            args = ["--tag", "toolchain-llvm-wasm-v0.0.0", "--dir", d]
            with self.assertRaises(SystemExit):
                rm.main(args)
            with self.assertRaises(ValueError):
                rm.main(args + ["--llvm-version", "not-llvm", "--llvm-revision", "1"])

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


def wasm_pack(out, guest, version, notice=b"notice", *, rows=1, repeat_hash=False, pack_guest=None):
    pack_guest = pack_guest or guest
    root = out.parent / f"relift-runtime-{pack_guest}-wasm32"
    (root / "licenses").mkdir(parents=True, exist_ok=True)
    path = "licenses/runtime-NOTICES"
    write(root, path, notice)
    row = {"path": path, "size": len(b"notice"), "sha256": hashlib.sha256(b"notice").hexdigest()}
    manifest = {"guest": pack_guest, "version": version, "target": "wasm32-wasip1",
                "files": [row] * rows}
    encoded = json.dumps(manifest)
    if repeat_hash:
        encoded = encoded.replace('"sha256":', '"sha256": "stale", "sha256":')
    write(root, "manifest.json", encoded.encode())
    archive = out / f"runtime-{guest}-wasm32.tar.zst"
    subprocess.run(["tar", "--zstd", "-cf", archive, "-C", root.parent, root.name], check=True)
    return archive


class RuntimeUpload(unittest.TestCase):
    def test_targeted_native_upload_with_browser_companion(self):
        with tempfile.TemporaryDirectory() as tmp:
            tag = 'runtime-gb-v1.2.3'
            out = Path(tmp) / 'dist'
            out.mkdir()
            wasm_pack(out, 'gb', '1.2.3')
            for target in rm.RUNTIME_TARGETS:
                write(out, f'runtime-gb-{target}.tar.zst', target.encode())
            manifest = rm.build(tag, out, 20, rm.RUNTIME_TARGETS)
            for name, data in rm.metadata(manifest).items():
                write(out, name, data)
            rm.verify_runtime(tag, out, 20, None, None)
            (out / 'runtime-gb-macos-x64.tar.zst').unlink()
            with self.assertRaises(ValueError):
                rm.verify_runtime(tag, out, 20, None, None)

    def test_mirror_indexes_linux_pack_with_library_identity(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            tag = "runtime-linux-v1.2.3"
            out = root / tag
            out.mkdir()
            write(out, "runtime-linux.tar.zst", b"source")
            pack = wasm_pack(out, "linux", "1.2.3", pack_guest="library")
            mirror = "https://mirror.example/relift"
            base = "https://github.com/USA-RedDragon/relift/releases/download"
            manifest = rm.build(tag, out, 20, rm.CLI_HOSTS, github_base=base, mirror_base=mirror)
            for name, data in rm.metadata(manifest).items():
                write(out, name, data)
            key, public = root / "key.pem", root / "public.pem"
            subprocess.run(["openssl", "genpkey", "-algorithm", "Ed25519", "-out", key], check=True)
            subprocess.run(["openssl", "pkey", "-in", key, "-pubout", "-out", public], check=True)
            subprocess.run(["openssl", "pkeyutl", "-sign", "-inkey", key, "-rawin", "-in", out / "manifest.json",
                            "-out", out / "manifest.json.sig"], check=True)
            index = rm.mirror_release(root, tag, public, mirror)
            self.assertIn({"name": pack.name, "size": pack.stat().st_size,
                           "browser_download_url": f"{base}/{tag}/{pack.name}"}, index["assets"])

    def test_rehashed_release_cannot_hide_stale_pack_notice(self):
        for guest in ("gb", "gba", "n64", "nds", "sms", "supervision", "linux"):
            with self.subTest(guest=guest), tempfile.TemporaryDirectory() as tmp:
                tag = f"runtime-{guest}-v1.2.3"
                out = Path(tmp) / "dist"
                out.mkdir()
                write(out, f"runtime-{guest}.tar.zst", b"source")
                for case, change in (("same size", {"notice": b"NOTICE"}),
                                     ("appended", {"notice": b"notice changed"}),
                                     ("duplicate", {"rows": 2}), ("missing", {"rows": 0}),
                                     ("duplicate hash", {"repeat_hash": True})):
                    with self.subTest(case=case):
                        wasm_pack(out, guest, "1.2.3", pack_guest="library" if guest == "linux" else guest,
                                  **change)
                        # A clean outer manifest and SHA256SUMS cover the changed archive.
                        targets = rm.CLI_HOSTS if guest == "linux" else rm.RUNTIME_TARGETS
                        for name, data in rm.metadata(rm.build(tag, out, 20, targets)).items():
                            write(out, name, data)
                        with self.assertRaisesRegex(ValueError, "runtime-NOTICES|duplicate key sha256"):
                            rm.verify_runtime(tag, out, 20, None, None)

    def test_verify_complete_release_before_upload(self):
        for guest in ("gb", "gba", "n64", "nds", "sms", "supervision", "linux", "gc"):
            with self.subTest(guest=guest), tempfile.TemporaryDirectory() as tmp:
                tag = f"runtime-{guest}-v1.2.3-rc-v2"
                out = Path(tmp) / "dist"
                out.mkdir()
                write(out, f"runtime-{guest}.tar.zst", b"source")
                wasm = guest in ("gb", "gba", "n64", "nds", "sms", "supervision", "linux")
                pack_guest = "library" if guest == "linux" else guest
                if wasm:
                    pack = wasm_pack(out, guest, "1.2.3-rc-v2", pack_guest=pack_guest)
                targets = rm.CLI_HOSTS if guest in ("gc", "linux") else rm.RUNTIME_TARGETS
                header = write(tmp, "abi.h", HEADER.encode())
                args = ["--tag", tag, "--dir", str(out), "--abi-header", str(header)]
                for target in targets:
                    args.extend(["--target", target])
                rm.main(args)
                rm.verify_runtime(tag, out, 20, None, None)
                manifest = out / "manifest.json"
                sums = out / "SHA256SUMS"
                original = manifest.read_bytes()
                checksums = sums.read_bytes()
                altered = json.loads(original)
                altered["version"] = "2.0.0"
                manifest.write_text(json.dumps(altered, indent=2) + "\n")
                with self.assertRaisesRegex(ValueError, "manifest.json"):
                    rm.verify_runtime(tag, out, 20, None, None)
                for field, value in (("sha256", "0" * 64), ("size", 99)):
                    altered = json.loads(original)
                    altered["assets"][0][field] = value
                    manifest.write_text(json.dumps(altered, indent=2) + "\n")
                    with self.assertRaisesRegex(ValueError, "manifest.json"):
                        rm.verify_runtime(tag, out, 20, None, None)
                manifest.write_bytes(original)
                sums.write_bytes(checksums + checksums)
                with self.assertRaisesRegex(ValueError, "SHA256SUMS"):
                    rm.verify_runtime(tag, out, 20, None, None)
                if wasm:
                    sums.write_bytes(checksums.splitlines(keepends=True)[1])
                    with self.assertRaisesRegex(ValueError, "SHA256SUMS"):
                        rm.verify_runtime(tag, out, 20, None, None)
                    # Even a consistent source-only manifest must not drop the browser pack.
                    pack.unlink()
                    rm.main(args)
                    with self.assertRaisesRegex(ValueError, "file set"):
                        rm.verify_runtime(tag, out, 20, None, None)
                    wasm_pack(out, guest, "1.2.3-rc-v2", pack_guest=pack_guest)
                    with self.assertRaisesRegex(ValueError, "manifest.json"):
                        rm.verify_runtime(tag, out, 20, None, None)

    def test_attachment_requires_signature_from_pinned_key(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "dist"
            out.mkdir()
            tag = "runtime-gb-v0.0.0"
            write(out, "runtime-gb.tar.zst", b"source")
            wasm_pack(out, "gb", "0.0.0")
            for name, data in rm.metadata(rm.build(tag, out, 20, rm.RUNTIME_TARGETS)).items():
                write(out, name, data)
            key = Path(tmp) / "key.pem"
            subprocess.run(["openssl", "genpkey", "-algorithm", "Ed25519", "-out", key], check=True)
            public = subprocess.check_output(["openssl", "pkey", "-in", key, "-pubout", "-outform", "DER"])
            signature = out / "manifest.json.sig"
            subprocess.run(["openssl", "pkeyutl", "-sign", "-inkey", key, "-rawin",
                            "-in", out / "manifest.json", "-out", signature], check=True)
            pin = public[-32:].hex()
            rm.verify_runtime(tag, out, 20, None, None, pin)
            signature.write_bytes(bytes(64))
            with self.assertRaisesRegex(ValueError, "invalid manifest signature"):
                rm.verify_runtime(tag, out, 20, None, None, pin)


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
