"""Exercise the ScreenFX archive and notice through the release manifest."""
import hashlib
import os
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import assemble_screenfx
import release_manifest as release

TAG = "toolchain-rustlib-screenfx-v0.1.0"
ROOT = Path(__file__).resolve().parents[2]
NOTICE = ROOT / "gpus/screenfx/NOTICE"


class ScreenFXRelease(unittest.TestCase):
    def test_manifest_pins_archive_and_carries_original_notice(self):
        with tempfile.TemporaryDirectory() as scratch:
            root = Path(scratch)
            archive = root / "librelift_screenfx.a"
            data = b"!<arch>\n"
            archive.write_bytes(data)
            tar = root / "fixture.tar"
            with tarfile.open(tar, "w", format=tarfile.USTAR_FORMAT) as pack:
                pack.add(archive, arcname=archive.name)
            out = root / "dist"
            out.mkdir()
            package = out / "toolchain-rustlib-screenfx-linux-x64.tar.zst"
            subprocess.run(["zstd", "-q", "-o", package, tar], check=True)
            notice = out / "rustlib-screenfx-LICENSE.txt"
            text = NOTICE.read_bytes()
            notice.write_bytes(text)
            args = dict(github_base="https://example.invalid", mirror_base="https://mirror.invalid")
            manifest = release.build(TAG, out, None, **args)
            self.assertEqual(manifest["rustlib"], {
                "relift_tag": TAG, "target": "x86_64-unknown-linux-gnu", "features": [],
                "archive": archive.name, "sha256": hashlib.sha256(data).hexdigest(),
            })
            self.assertEqual(manifest["assets"][0]["host"], "linux-x64")
            self.assertEqual(manifest["sidecars"][0]["sha256"], hashlib.sha256(text).hexdigest())
            notice.write_bytes(text + b"\n")
            with self.assertRaisesRegex(ValueError, "ScreenFX notice"):
                release.build(TAG, out, None, **args)

    def test_signed_package_readback_rejects_changed_notice(self):
        with tempfile.TemporaryDirectory() as scratch:
            root = Path(scratch)
            inputs = root / "inputs"
            inputs.mkdir()
            files = {"librelift_screenfx.a": b"!<arch>\n", "screenfx-NOTICES.txt": NOTICE.read_bytes()}
            for name, body in files.items():
                (inputs / name).write_bytes(body)
            (inputs / "SHA256SUMS").write_text("".join(
                f"{hashlib.sha256(body).hexdigest()}  {name}\n" for name, body in files.items()))
            tag = "toolchain-rustlib-screenfx-v" + (ROOT / "gpus/screenfx/RELEASE").read_text().strip()
            staged = root / "staged"
            staged.mkdir()
            out = root / tag
            mirror = "https://mirror.invalid"
            github = "https://github.com/USA-RedDragon/relift/releases/download"
            env = dict(os.environ, GITHUB_REPOSITORY="USA-RedDragon/relift", MIRROR_BASE=mirror,
                       RUNNER_TEMP=scratch)
            private = root / "key"
            public = root / "key.pub"
            subprocess.run(["openssl", "genpkey", "-algorithm", "ED25519", "-out", private], check=True)
            subprocess.run(["openssl", "pkey", "-in", private, "-pubout", "-out", public], check=True)
            der = subprocess.check_output(["openssl", "pkey", "-pubin", "-in", public, "-outform", "DER"])
            env.update(MANIFEST_SIGNING_KEY=private.read_text(), MANIFEST_PUBLIC_KEY_HEX=der[-32:].hex())
            for host in release.SCREENFX_TARGETS:
                partial = staged / f"screenfx-{host}"
                subprocess.run(["bash", ROOT / "scripts/ci/package-screenfx.sh", tag, inputs, partial, host],
                               env=env, check=True)
                subprocess.run(["bash", ROOT / "scripts/ci/release-extras.sh", "sign", partial], env=env, check=True)
            key = env["MANIFEST_PUBLIC_KEY_HEX"]
            assemble_screenfx.assemble(tag, staged, out, github, mirror, key)
            manifest = release.build(tag, out, None, require_all=True, github_base=github, mirror_base=mirror)
            self.assertEqual({row["host"]: row["target"] for row in manifest["assets"]}, release.SCREENFX_TARGETS)
            self.assertEqual(set(manifest["rustlibs"]), release.SCREENFX_TARGETS.keys())
            for host, row in manifest["rustlibs"].items():
                self.assertEqual(row["target"], release.SCREENFX_TARGETS[host])
                self.assertEqual(row["sha256"], hashlib.sha256(files["librelift_screenfx.a"]).hexdigest())
            subprocess.run(["bash", ROOT / "scripts/ci/release-extras.sh", "sign", out], env=env, check=True)
            self.assertEqual(release.mirror_release(root, tag, public, mirror)["tag_name"], tag)
            (out / "rustlib-screenfx-LICENSE.txt").write_bytes(b"changed")
            with self.assertRaisesRegex(ValueError, "size or SHA-256"):
                release.mirror_release(root, tag, public, mirror)
            partial = staged / "screenfx-ios-arm64"
            sig = partial / "manifest.json.sig"
            sig.write_bytes(bytes(64))
            with self.assertRaisesRegex(ValueError, "signature"):
                assemble_screenfx.assemble(tag, staged, root / "bad-signature", github, mirror, key)
            partial.rename(root / "missing")
            with self.assertRaisesRegex(ValueError, "incomplete"):
                assemble_screenfx.assemble(tag, staged, root / "bad-matrix", github, mirror, key)


if __name__ == "__main__":
    unittest.main()
