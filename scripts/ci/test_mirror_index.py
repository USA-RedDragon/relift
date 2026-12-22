"""Stage the mirror catalog with real release manifests and detached signatures."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


CI = Path(__file__).resolve().parent
GITHUB = "https://github.com/USA-RedDragon/relift/releases/download"
MIRROR = "https://mirror.example/relift"


class MirrorIndex(unittest.TestCase):
    def setUp(self):
        root = tempfile.TemporaryDirectory()
        self.addCleanup(root.cleanup)
        self.root = Path(root.name)
        self.key = self.root / "key.pem"
        self.pub = self.root / "public.pem"
        self.out = self.root / "index.json"
        self.header = self.root / "abi.h"
        self.header.write_text("#define RL_ABI_VERSION 20u\n")
        self.releases = self.root / "releases"
        self.releases.mkdir()
        subprocess.run(["openssl", "genpkey", "-algorithm", "ED25519", "-out", self.key], check=True)
        subprocess.run(["openssl", "pkey", "-in", self.key, "-pubout", "-out", self.pub], check=True)

    def stage(self, tag, assets, mirror=MIRROR):
        folder = self.releases / tag
        folder.mkdir()
        for name in assets:
            (folder / name).write_bytes((tag + name).encode())
        args = [sys.executable, "-I", CI / "release_manifest.py", "--tag", tag,
                "--dir", folder, "--abi-header", self.header,
                "--github-base", GITHUB, "--mirror-base", mirror]
        if tag.startswith("runtime-"):
            args += ["--target", "linux-x64"]
        if tag.startswith("toolchain-llvm-wasm-"):
            args += ["--llvm-version", "22.1.8", "--llvm-revision", "1"]
        if tag.startswith("toolchain-appimage-runtime-"):
            args += ["--appimage-upstream", "toolchain-appimage-runtime-20251108-r2"]
        subprocess.run(args, check=True)
        subprocess.run(["bash", CI / "release-extras.sh", "sign", folder], check=True,
                       stdout=subprocess.DEVNULL, env={**os.environ, "RUNNER_TEMP": str(self.root),
                                                     "MANIFEST_SIGNING_KEY": self.key.read_text()})
        return folder

    def build(self, *tags):
        return subprocess.run([sys.executable, "-I", CI / "release_manifest.py", "mirror-index",
                               "--root", self.releases, "--public-key", self.pub,
                               "--mirror-base", MIRROR, "--output", self.out, *tags],
                              text=True, capture_output=True)

    def refused(self, result, message):
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(message, result.stderr)
        self.assertFalse(self.out.exists())

    def test_projects_the_signed_release_contract_without_rewriting_urls(self):
        cli = "cli-v0.0.0"
        preview = "runtime-gb-v0.0.0-rc.1"
        runtime = self.stage(preview, ["runtime-gb.tar.zst"])
        self.stage(cli, ["relift-linux-x64"])
        self.stage("runtime-gba-v0.0.0", ["runtime-gba.tar.zst"])  # not selected
        result = self.build(preview, cli)
        self.assertEqual(result.returncode, 0, result.stderr)
        first = self.out.read_bytes()
        rows = json.loads(first)
        self.assertEqual([(r["tag_name"], r["draft"], r["prerelease"]) for r in rows],
                         [(cli, False, False), (preview, False, True)])
        files = {a["name"]: a for a in rows[1]["assets"]}
        for name in ("manifest.json", "manifest.json.sig", "SHA256SUMS"):
            self.assertEqual(files[name], {"name": name, "size": (runtime / name).stat().st_size,
                                           "browser_download_url": f"{MIRROR}/{preview}/{name}"})
        asset = json.loads((runtime / "manifest.json").read_bytes())["assets"][0]
        self.assertEqual(files[asset["name"]], {"name": asset["name"], "size": asset["size"],
                                               "browser_download_url": asset["urls"][0]})
        again = self.build(cli, preview)
        self.assertNotEqual(again.returncode, 0)
        self.assertEqual(self.out.read_bytes(), first)
        self.out.unlink()
        result = self.build(cli, preview)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(self.out.read_bytes(), first)

    def test_refuses_rehashed_or_replaced_manifest_without_valid_signature(self):
        tag = "cli-v0.0.0"
        folder = self.stage(tag, ["relift-linux-x64"])
        with (folder / "manifest.json").open("ab") as manifest:
            manifest.write(b" ")
        self.refused(self.build(tag), "signature")

    def test_refuses_same_size_changed_asset(self):
        tag = "runtime-gb-v0.0.0"
        folder = self.stage(tag, ["runtime-gb.tar.zst"])
        asset = folder / "runtime-gb.tar.zst"
        asset.write_bytes(b"!" * asset.stat().st_size)
        self.refused(self.build(tag), "SHA-256")

    def test_refuses_when_signed_mirror_url_disagrees(self):
        tag = "runtime-gb-v0.0.0"
        self.stage(tag, ["runtime-gb.tar.zst"], "https://other.example")
        self.refused(self.build(tag), "mirror address")

    def test_indexes_toolchain_with_its_relift_version(self):
        tag = "toolchain-llvm-wasm-v0.0.0"
        self.stage(tag, ["relift-llvm-wasm-0.0.0.tar.zst"])
        result = self.build(tag)
        self.assertEqual(result.returncode, 0, result.stderr)
        [row] = json.loads(self.out.read_bytes())
        self.assertEqual(row["tag_name"], tag)
        self.assertFalse(row["prerelease"])
        self.assertEqual(row["assets"][0]["browser_download_url"],
                         f"{GITHUB}/{tag}/relift-llvm-wasm-0.0.0.tar.zst")

    def test_refuses_native_tools_with_a_wrong_host_even_if_signed(self):
        tag = "toolchain-nasm-v1.0.0"
        folder = self.stage(tag, ["nasm-linux-x64", "nasm-macos-x64", "nasm-windows-x64.exe", "nasm-LICENSE.txt"])
        manifest_path = folder / "manifest.json"
        manifest = json.loads(manifest_path.read_bytes())
        manifest["assets"][0]["host"] = "macos-arm64"
        manifest_path.write_text(json.dumps(manifest))
        subprocess.run(["openssl", "pkeyutl", "-sign", "-rawin", "-in", manifest_path,
                        "-inkey", self.key, "-out", folder / "manifest.json.sig"], check=True)
        self.refused(self.build(tag), "host artifacts or notice")

    def test_indexes_the_appimage_stubs_and_matching_source_offer(self):
        tag = "toolchain-appimage-runtime-v0.0.0"
        files = ["runtime-x86_64", "runtime-aarch64", "type2-runtime-20251108.tar.gz",
                 "appimage-runtime-20251108-relink.tar.gz", "appimage-runtime-NOTICES.txt"]
        folder = self.stage(tag, files)
        result = self.build(tag)
        self.assertEqual(result.returncode, 0, result.stderr)
        [row] = json.loads(self.out.read_bytes())
        self.assertEqual(row["tag_name"], tag)
        self.assertEqual({a["name"] for a in row["assets"]}, set(files) | {
            "manifest.json", "manifest.json.sig", "SHA256SUMS"})
        manifest = json.loads((folder / "manifest.json").read_bytes())
        self.assertEqual(manifest["upstream"], {"revision": "toolchain-appimage-runtime-20251108-r2"})
        self.assertNotIn("abi", manifest)

    def test_signed_cli_notice_is_indexed_without_becoming_an_executable(self):
        tag = "cli-v0.0.0"
        binary = "relift-linux-x64"
        notice = "relift-cli-LICENSE.txt"
        folder = self.stage(tag, [binary, notice])
        manifest = json.loads((folder / "manifest.json").read_bytes())
        self.assertEqual([a["name"] for a in manifest["assets"]], [binary])
        self.assertEqual([a["name"] for a in manifest["sidecars"]], [notice])
        result = self.build(tag)
        self.assertEqual(result.returncode, 0, result.stderr)
        [release] = json.loads(self.out.read_bytes())
        [row] = [a for a in release["assets"] if a["name"] == notice]
        self.assertEqual(row["browser_download_url"], f"{GITHUB}/{tag}/{notice}")

    def test_refuses_missing_signature(self):
        tag = "cli-v0.0.0"
        folder = self.stage(tag, ["relift-linux-x64"])
        (folder / "manifest.json.sig").unlink()
        self.refused(self.build(tag), "manifest.json.sig")


if __name__ == "__main__":
    unittest.main()
