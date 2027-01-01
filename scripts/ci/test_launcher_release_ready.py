"""Offline positive and negative controls for the launcher release gate."""
import contextlib
import io
import json
from pathlib import Path
import runpy
import unittest

ROOT = Path(__file__).resolve().parents[2]
FILE = ROOT / "launcher/release_ready.py"
PRIMARY = "https://github.com/USA-RedDragon/relift/releases/download"
MIRROR = "https://mirror.example/relift"
TAG = "cli-v0.0.0"


class Readiness(unittest.TestCase):
    def setUp(self):
        self.assertTrue(FILE.is_file(), "the launcher has no component readiness gate")
        module = runpy.run_path(str(FILE))
        self.check = module["check"]
        self.optional = module["OPTIONAL_KITS"]
        self.tags = [TAG, "runtime-gb-v0.0.0"]
        self.stage(self.tags)

    def stage(self, tags):
        self.response = {}
        rows = []
        for tag in tags:
            name = "relift-linux-x64" if tag == TAG else tag.split("-v")[0] + ".tar.zst"
            entries = [{"name": n, "size": 17, "urls": [f"{PRIMARY}/{tag}/{n}", f"{MIRROR}/{tag}/{n}"]}
                       for n in ([name, "relift-cli-LICENSE.txt"] if tag == TAG else [name])]
            body = json.dumps({"tag": tag, "assets": entries[:1], "sidecars": entries[1:]}).encode()
            sig = f"signature over {tag}".encode()
            assets = [{"name": item["name"], "size": item["size"], "browser_download_url": item["urls"][0]}
                      for item in entries]
            for name, data in (("manifest.json", body), ("manifest.json.sig", sig)):
                url = f"{MIRROR}/{tag}/{name}"
                self.response[url] = self.response[f"{PRIMARY}/{tag}/{name}"] = data
                assets.append({"name": name, "size": len(data), "browser_download_url": url})
            rows.append({"tag_name": tag, "draft": False, "prerelease": False, "assets": assets})
        self.put_index(rows)
        self.calls = []

    def put_index(self, rows):
        body = json.dumps(rows).encode()
        self.response[f"{MIRROR}/index.json"] = body
        self.response[f"{MIRROR}/index.json.sig"] = b"root signature over " + body

    def download(self, url):
        self.calls.append(url)
        if url not in self.response:
            raise ValueError(f"not available: {url}")
        return self.response[url]

    def verify(self, manifest, signature):
        parsed = json.loads(manifest)
        if isinstance(parsed, list):
            if signature != b"root signature over " + manifest:
                raise ValueError("invalid root index signature")
            return
        tag = parsed["tag"]
        if signature != f"signature over {tag}".encode():
            raise ValueError(f"invalid signature: {tag}")

    def test_missing_optional_kit_names_the_guest_without_blocking_baseline(self):
        self.stage([*self.tags, "runtime-supervision-v2.0.0-rc.1"])
        warning = io.StringIO()
        with contextlib.redirect_stderr(warning):
            count = self.check(MIRROR, self.tags, self.download, self.verify, self.optional)
        self.assertIn("runtime-supervision", warning.getvalue())
        self.assertEqual(count, len(self.tags))

    def test_latest_stable_optional_kit_must_verify_once_released(self):
        tag = "runtime-supervision-v1.10.0"
        self.stage([*self.tags, "runtime-supervision-v1.9.0", tag])
        count = self.check(MIRROR, self.tags, self.download, self.verify, self.optional)
        self.assertEqual(count, len(self.tags) + 1)
        self.assertIn(f"{PRIMARY}/{tag}/manifest.json.sig", self.calls)
        del self.response[f"{PRIMARY}/{tag}/manifest.json"]
        with self.assertRaisesRegex(ValueError, tag):
            self.check(MIRROR, self.tags, self.download, self.verify, self.optional)

    def test_requires_detached_root_signature_before_checking_components(self):
        del self.response[f"{MIRROR}/index.json.sig"]
        with self.assertRaisesRegex(ValueError, r"index\.json\.sig"):
            self.check(MIRROR, self.tags, self.download, self.verify)
        self.assertEqual(self.calls, [f"{MIRROR}/index.json", f"{MIRROR}/index.json.sig"])

    def test_rejects_edited_root_catalog_before_checking_components(self):
        self.response[f"{MIRROR}/index.json"] += b" "
        with self.assertRaisesRegex(ValueError, "invalid root index signature"):
            self.check(MIRROR, self.tags, self.download, self.verify)
        self.assertEqual(self.calls, [f"{MIRROR}/index.json", f"{MIRROR}/index.json.sig"])

    def test_requires_public_primary_and_identical_mirror_metadata(self):
        self.check(MIRROR, self.tags, self.download, self.verify)
        for tag in self.tags:
            for name in ("manifest.json", "manifest.json.sig"):
                self.assertIn(f"{PRIMARY}/{tag}/{name}", self.calls)
                self.assertIn(f"{MIRROR}/{tag}/{name}", self.calls)

    def test_rejects_missing_component_even_if_another_component_is_released(self):
        with self.assertRaisesRegex(ValueError, "runtime-nds-v0.0.0"):
            self.check(MIRROR, self.tags + ["runtime-nds-v0.0.0"], self.download, self.verify)

    def test_rejects_mirror_only_when_primary_has_not_released(self):
        del self.response[f"{PRIMARY}/{TAG}/manifest.json"]
        with self.assertRaisesRegex(ValueError, "not available"):
            self.check(MIRROR, self.tags, self.download, self.verify)

    def test_rejects_unusable_mirror_payload_rows(self):
        url = f"{MIRROR}/index.json"
        original = self.response[url]
        for issue in ("missing", "duplicate", "size", "address", "notice"):
            with self.subTest(issue=issue):
                rows = json.loads(original)
                assets = rows[0]["assets"]
                if issue == "missing":
                    assets.pop(0)
                elif issue == "duplicate":
                    assets.append(assets[0])
                elif issue == "size":
                    assets[0]["size"] += 1
                elif issue == "address":
                    assets[0]["browser_download_url"] = MIRROR
                else:
                    assets.pop(1)
                self.put_index(rows)
                with self.assertRaisesRegex(ValueError, "mirror.*relift-"):
                    self.check(MIRROR, self.tags, self.download, self.verify)

    def replace_manifest(self, body):
        data = json.dumps(body).encode()
        for host in (MIRROR, PRIMARY):
            self.response[f"{host}/{TAG}/manifest.json"] = data
        url = f"{MIRROR}/index.json"
        rows = json.loads(self.response[url])
        rows[0]["assets"][-2]["size"] = len(data)
        self.put_index(rows)

    def test_rejects_empty_or_duplicate_signed_assets(self):
        original = self.response[f"{PRIMARY}/{TAG}/manifest.json"]
        for count in (0, 2):
            with self.subTest(count=count):
                body = json.loads(original)
                body["assets"] *= count
                self.replace_manifest(body)
                with self.assertRaisesRegex(ValueError, "signed.*asset"):
                    self.check(MIRROR, self.tags, self.download, self.verify)

    def test_rejects_missing_signed_fallback_address(self):
        body = json.loads(self.response[f"{PRIMARY}/{TAG}/manifest.json"])
        body["assets"][0]["urls"].pop()
        self.replace_manifest(body)
        with self.assertRaisesRegex(ValueError, "mirror.*relift-"):
            self.check(MIRROR, self.tags, self.download, self.verify)

    def test_rejects_wrong_mirror_manifest(self):
        self.response[f"{MIRROR}/{TAG}/manifest.json"] = b"different"
        with self.assertRaisesRegex(ValueError, "mirror.*differs"):
            self.check(MIRROR, self.tags, self.download, self.verify)

    def test_rejects_equal_but_unauthenticated_metadata(self):
        for host in (MIRROR, PRIMARY):
            sig = f"{host}/{TAG}/manifest.json.sig"
            self.response[sig] = b"!" * len(self.response[sig])
        with self.assertRaisesRegex(ValueError, "invalid signature"):
            self.check(MIRROR, self.tags, self.download, self.verify)


if __name__ == "__main__":
    unittest.main()
