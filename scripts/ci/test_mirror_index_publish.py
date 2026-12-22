"""Offline publication checks for the root mirror index."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

import release_manifest
import mirror_index

MIRROR = "https://mirror.example/relift"
CLI = "cli-v1.2.3"
RUNTIME = "runtime-gb-v2.1.0-rc.1"


class IndexPublication(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.work = Path(tmp.name)
        self.fixture = self.work / "fixtures"
        self.fixture.mkdir()
        self.bundle = self.work / "mirror-index"
        self.key = self.work / "private.pem"
        self.pub = self.work / "public.pem"
        subprocess.run(["openssl", "genpkey", "-algorithm", "ED25519", "-out", self.key], check=True)
        subprocess.run(["openssl", "pkey", "-in", self.key, "-pubout", "-out", self.pub], check=True)
        self.primary = {}
        self.catalog = {}
        self.readback = []
        self.downloads = []
        self.release(CLI, "relift-linux-x64")
        self.release(RUNTIME, "runtime-gb.tar.zst", prerelease=True)

    def sign(self, file):
        subprocess.run(["openssl", "pkeyutl", "-sign", "-rawin", "-inkey", self.key,
                        "-in", file, "-out", file.with_suffix(file.suffix + ".sig")], check=True)

    def release(self, tag, *names, prerelease=False):
        directory = self.fixture / tag
        directory.mkdir()
        for name in names:
            (directory / name).write_bytes(f"{tag}: {name}".encode())
        manifest = release_manifest.build(tag, directory, 20, ("linux-x64",),
                                          github_base=mirror_index.PRIMARY, mirror_base=MIRROR)
        for name, data in release_manifest.metadata(manifest).items():
            (directory / name).write_bytes(data)
        self.sign(directory / "manifest.json")
        assets = []
        for file in sorted(directory.iterdir()):
            url = f"{mirror_index.PRIMARY}/{tag}/{file.name}"
            self.primary[url] = file
            assets.append({"name": file.name, "size": file.stat().st_size,
                           "browser_download_url": url, "state": "uploaded"})
        self.catalog[tag] = {"draft": False, "tag_name": tag, "prerelease": prerelease,
                             "published_at": "2026-12-19T21:00:00Z", "assets": assets}

    def fetch(self, url, destination, limit):
        self.downloads.append(url)
        if url.startswith(mirror_index.API + "/"):
            self.assertEqual(limit, 4 * 1024 * 1024)
            destination.write_text(json.dumps(self.catalog[url.rsplit("/", 1)[1]]))
        else:
            fixture = self.primary[url]
            self.assertEqual(limit, fixture.stat().st_size)
            shutil.copyfile(fixture, destination)

    def check_readback(self, directory, tag, mirror):
        self.assertEqual(mirror, MIRROR)
        self.assertEqual({p.name: p.read_bytes() for p in directory.iterdir()},
                         {p.name: p.read_bytes() for p in (self.fixture / tag).iterdir()})
        self.readback.append(tag)

    def stage(self, *tags):
        with patch.object(mirror_index, "fetch", self.fetch), patch.object(mirror_index, "readback", self.check_readback):
            mirror_index.stage(self.bundle, tags, self.pub, MIRROR)

    def test_reads_public_releases_and_projects_compatible_catalog(self):
        self.stage(RUNTIME, CLI)
        self.assertCountEqual(self.readback, [RUNTIME, CLI])
        self.assertEqual({f.name for f in self.bundle.iterdir()}, {"index.json"})
        rows = json.loads((self.bundle / "index.json").read_bytes())
        self.assertEqual([(r["tag_name"], r["draft"], r["prerelease"]) for r in rows],
                         [(CLI, False, False), (RUNTIME, False, True)])
        self.assertEqual(set(rows[0]), {"tag_name", "draft", "prerelease", "assets"})
        for row in rows:
            tag = row["tag_name"]
            paths = {a["name"]: a["browser_download_url"] for a in row["assets"]}
            self.assertEqual(paths, {
                file.name: f"{MIRROR if file.name in mirror_index.METADATA else mirror_index.PRIMARY}/{tag}/{file.name}"
                for file in (self.fixture / tag).iterdir()})

    def test_requires_published_nondraft_release_before_download(self):
        for field, value in (("draft", True), ("published_at", None),
                             ("prerelease", True), ("tag_name", "cli-v9.9.9")):
            with self.subTest(field=field):
                old = self.catalog[CLI][field]
                self.catalog[CLI][field] = value
                self.downloads.clear()
                with self.assertRaisesRegex(ValueError, "public release"):
                    self.stage(CLI)
                self.catalog[CLI][field] = old
                self.assertEqual(self.downloads, [f"{mirror_index.API}/{CLI}"])
                self.assertFalse((self.bundle / "index.json").exists())

    def test_rejects_untrusted_asset_name_or_address_before_asset_download(self):
        asset = self.catalog[CLI]["assets"][0]
        for field, value in (("name", "../index.json"), ("browser_download_url", "https://other.example/file")):
            with self.subTest(field=field):
                old = asset[field]
                asset[field] = value
                self.downloads.clear()
                with self.assertRaisesRegex(ValueError, "invalid GitHub asset"):
                    self.stage(CLI)
                asset[field] = old
                self.assertEqual(self.downloads, [f"{mirror_index.API}/{CLI}"])

    def test_does_not_generate_index_for_changed_payload(self):
        file = self.fixture / CLI / "relift-linux-x64"
        file.write_bytes(b"!" * file.stat().st_size)
        with self.assertRaisesRegex(ValueError, "SHA-256"):
            self.stage(CLI)
        self.assertFalse((self.bundle / "index.json").exists())
        self.assertEqual(self.readback, [])

    def test_does_not_generate_index_for_mirror_readback_failure(self):
        with patch.object(mirror_index, "fetch", self.fetch), patch.object(
                mirror_index, "readback", side_effect=ValueError("readback mismatch")):
            with self.assertRaisesRegex(ValueError, "readback mismatch"):
                mirror_index.stage(self.bundle, [CLI], self.pub, MIRROR)
        self.assertFalse((self.bundle / "index.json").exists())

    def test_refuses_duplicate_and_invalid_component_tags_before_contacting_github(self):
        for tags in ((CLI, CLI), ("launcher-v0.0.0",), ("cli-v1.2.3\n",)):
            with self.subTest(tags=tags), self.assertRaises(ValueError):
                self.stage(*tags)
        self.assertEqual(self.downloads, [])

    def seal(self):
        self.stage(CLI)
        self.sign(self.bundle / "index.json")
        mirror_index.seal(self.bundle, self.pin())

    def pin(self):
        der = subprocess.check_output(["openssl", "pkey", "-pubin", "-in", self.pub, "-outform", "DER"])
        return der[-32:].hex()

    def test_seal_and_verify_authenticates_exact_index_and_checksum(self):
        self.seal()
        mirror_index.verify(self.bundle, self.pin())
        self.assertEqual((self.bundle / "index.json.sig").stat().st_size, 64)
        self.assertEqual((self.bundle / "index.json.sha256").read_bytes(),
                         subprocess.check_output(["sha256sum", "index.json", "index.json.sig"], cwd=self.bundle))

    def test_rehashed_index_is_not_authenticated(self):
        self.seal()
        with (self.bundle / "index.json").open("ab") as index:
            index.write(b" ")
        (self.bundle / "index.json.sha256").write_bytes(
            subprocess.check_output(["sha256sum", "index.json", "index.json.sig"], cwd=self.bundle))
        with self.assertRaisesRegex(ValueError, "signature"):
            mirror_index.verify(self.bundle, self.pin())

    def test_signed_component_manifest_does_not_verify_as_an_index(self):
        self.bundle.mkdir()
        for name in ("manifest.json", "manifest.json.sig"):
            shutil.copyfile(self.fixture / CLI / name, self.bundle / name.replace("manifest", "index"))
        with self.assertRaisesRegex(ValueError, "release array"):
            mirror_index.seal(self.bundle, self.pin())
        (self.bundle / "index.json.sha256").write_bytes(
            subprocess.check_output(["sha256sum", "index.json", "index.json.sig"], cwd=self.bundle))
        with self.assertRaisesRegex(ValueError, "release array"):
            mirror_index.verify(self.bundle, self.pin())

    def test_checksum_must_cover_exact_signed_members(self):
        self.seal()
        with (self.bundle / "index.json.sha256").open("ab") as sums:
            sums.write(b"extra\n")
        with self.assertRaisesRegex(ValueError, "checksum"):
            mirror_index.verify(self.bundle, self.pin())

    def test_bundle_rejects_extra_or_linked_files(self):
        self.seal()
        extra = self.bundle / "extra"
        extra.write_text("not allowed")
        with self.assertRaisesRegex(ValueError, "exactly"):
            mirror_index.verify(self.bundle, self.pin())
        extra.unlink()
        index = self.bundle / "index.json"
        index.rename(extra)
        other = self.work / "outside.json"
        extra.rename(other)
        index.symlink_to(other)
        with self.assertRaisesRegex(ValueError, "regular"):
            mirror_index.verify(self.bundle, self.pin())

    def transfer_fixture(self, **overrides):
        bucket = self.work / "bucket"
        bucket.mkdir()
        (bucket / "index.json").write_bytes(b"old index bytes")
        (bucket / "index.json.sig").write_bytes(b"old signature")
        (bucket / "index.json.sha256").write_bytes(b"old checksum")
        sentinels = {"root.txt": b"root"}
        for tag in self.catalog:
            shutil.copytree(self.fixture / tag, bucket / tag)
            (self.fixture / f"{tag}.json").write_text(json.dumps(self.catalog[tag]))
            sentinels.update({f"{tag}/{file.name}": file.read_bytes() for file in (bucket / tag).iterdir()})
        for name, data in sentinels.items():
            (bucket / name).write_bytes(data)
        log = self.work / "transfer.log"
        log.touch()
        bin_dir = self.work / "bin"
        bin_dir.mkdir()
        for tool in ("aws", "curl", "cargo"):
            path = bin_dir / tool
            path.write_text(f"#!{sys.executable} -EB\n" + TRANSFER_TOOL)
            path.chmod(0o700)
        env = {**os.environ, "PATH": f"{bin_dir}:{os.environ['PATH']}", "MIRROR_BASE": MIRROR,
               "RUNNER_TEMP": str(self.work), "MANIFEST_PUBLIC_KEY_HEX": self.pin(),
               "FAKE_PRIMARY": str(self.fixture), "FAKE_BUCKET": str(bucket), "FAKE_LOG": str(log),
               "REAL_CARGO": shutil.which("cargo") or "cargo", **overrides}
        credentials = {"R2_ACCOUNT_ID": "example", "R2_BUCKET": "test-bucket",
                       "R2_ACCESS_KEY_ID": "fixture-id", "R2_SECRET_ACCESS_KEY": "fixture-key"}
        return env, credentials, log, bucket, sentinels

    def assert_sentinels(self, bucket, sentinels):
        for name, data in sentinels.items():
            self.assertEqual((bucket / name).read_bytes(), data)
        self.assertEqual({p.relative_to(bucket).as_posix() for p in bucket.rglob("*") if p.is_file()},
                         {"index.json", "index.json.sig", "index.json.sha256", *sentinels})

    def publish(self, **overrides):
        env, credentials, log, bucket, sentinels = self.transfer_fixture(**overrides)
        result = subprocess.run(["bash", mirror_index.EXTRAS.with_name("mirror-index-publish.sh"), self.bundle],
                                text=True, capture_output=True, env={**env, **credentials})
        self.assert_sentinels(bucket, sentinels)
        return result, log.read_text().splitlines(), bucket

    def test_workflow_stages_signs_and_publishes_with_existing_tools(self):
        env, credentials, log, bucket, sentinels = self.transfer_fixture()
        root = mirror_index.EXTRAS.resolve().parents[2]
        workflow = root / ".github/workflows/mirror-index.yaml"
        stage, sign, seal, publish = [line.strip().removeprefix("run: ")
                                      for line in workflow.read_text().splitlines() if line.strip().startswith("run: ")]
        for command, extra in ((stage, {"RELEASE_TAGS": f"{RUNTIME} {CLI}"}),
                               (sign, {"MANIFEST_SIGNING_KEY": self.key.read_text()}),
                               (seal, {}), (publish, credentials)):
            result = subprocess.run(["bash", "-euo", "pipefail", "-c", command], cwd=root,
                                    text=True, capture_output=True, env={**env, **extra})
            self.assertEqual(result.returncode, 0, result.stderr)
            if command in {sign, publish}:
                self.assertIn("keyguard:", result.stdout + result.stderr)
        snapshot = self.work / "downloaded-index"
        snapshot.mkdir()
        for name in ("index.json", "index.json.sig", "index.json.sha256"):
            shutil.copyfile(bucket / name, snapshot / name)
        mirror_index.verify(snapshot, self.pin())
        self.assert_sentinels(bucket, sentinels)
        self.assertEqual((bucket / "index.json").read_bytes(), (self.bundle / "index.json").read_bytes())
        trace = log.read_text().splitlines()
        scanner = trace.index("scan:index.json,index.json.sha256,index.json.sig")
        for tag in (CLI, RUNTIME):
            for file in (self.fixture / tag).iterdir():
                self.assertLess(trace.index(f"primary:{tag}/{file.name}"), scanner)
                self.assertLess(trace.index(f"get:{tag}/{file.name}"), scanner)
        self.assertLess(scanner, trace.index("put:index.json"))

    def test_scans_bundle_and_promotes_pointer_last(self):
        self.seal()
        result, log, bucket = self.publish()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(log[0], "scan:index.json,index.json.sha256,index.json.sig")
        self.assertEqual([line for line in log if line.startswith("put:")],
                         ["put:index.json.sig", "put:index.json.sha256", "put:index.json"])
        commit = log.index("put:index.json")
        self.assertCountEqual([line for line in log[1:commit] if line.startswith("get:")],
                              ["get:index.json.sig", "get:index.json.sha256"])
        self.assertCountEqual(log[commit + 1:], ["get:index.json", "get:index.json.sig", "get:index.json.sha256"])
        for file in self.bundle.iterdir():
            self.assertEqual(file.read_bytes(), (bucket / file.name).read_bytes())

    def test_failed_scan_does_not_touch_any_object(self):
        self.seal()
        result, log, bucket = self.publish(BREAK_SCAN="1")
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertEqual(log, ["scan:index.json,index.json.sha256,index.json.sig"])
        self.assertEqual((bucket / "index.json").read_bytes(), b"old index bytes")

    def test_failed_sidecar_readback_leaves_previous_pointer(self):
        self.seal()
        result, log, bucket = self.publish(BREAK_READBACK="index.json.sig")
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertIn("get:index.json.sig", log)
        self.assertNotIn("put:index.json", log)
        self.assertEqual((bucket / "index.json").read_bytes(), b"old index bytes")

    def test_failed_pointer_readback_is_not_success(self):
        self.seal()
        result, log, bucket = self.publish(BREAK_READBACK="index.json")
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertLess(log.index("put:index.json"), log.index("get:index.json"))
        self.assertEqual((bucket / "index.json").read_bytes(), (self.bundle / "index.json").read_bytes())


TRANSFER_TOOL = '''import os
from pathlib import Path
import shutil
import sys
from urllib.parse import urlsplit

command, *args = sys.argv
mode = Path(command).name
log = Path(os.environ["FAKE_LOG"])
bucket = Path(os.environ["FAKE_BUCKET"])

def record(event):
    with log.open("a") as stream:
        stream.write(event + "\\n")

if mode == "aws":
    assert args[:2] == ["s3", "cp"], args
    assert "--recursive" not in args and "--no-follow-symlinks" in args
    assert os.environ["AWS_ACCESS_KEY_ID"] == "fixture-id"
    assert os.environ["AWS_SECRET_ACCESS_KEY"] == "fixture-key"
    assert args[args.index("--endpoint-url") + 1] == "https://example.r2.cloudflarestorage.com"
    assert args[args.index("--cache-control") + 1] == "no-store"
    source, dest = Path(args[2]), args[3]
    assert dest == f"s3://test-bucket/{source.name}", dest
    assert source.name in {"index.json", "index.json.sig", "index.json.sha256"}
    record(f"put:{source.name}")
    shutil.copyfile(source, bucket / source.name)
elif mode == "curl":
    assert not any(os.environ.get(key) for key in ("AWS_ACCESS_KEY_ID", "AWS_SECRET_ACCESS_KEY",
                   "R2_ACCESS_KEY_ID", "R2_SECRET_ACCESS_KEY", "MANIFEST_SIGNING_KEY", "GH_TOKEN"))
    primary = Path(os.environ["FAKE_PRIMARY"])
    [url] = [arg for arg in args if arg.startswith("https://")]
    parsed = urlsplit(url)
    assert args[args.index("--proto") + 1] == "=https"
    if parsed.hostname == "mirror.example":
        name = parsed.path.removeprefix("/relift/")
        source = (bucket / name).resolve()
        assert source.is_relative_to(bucket)
        record(f"get:{name}")
        assert parsed.query.startswith("relift-readback=")
        assert args[args.index("--max-redirs") + 1] == "0"
        sys.stdout.buffer.write(b"corrupt" if source.name == os.environ.get("BREAK_READBACK") else source.read_bytes())
    else:
        assert args[args.index("--proto-redir") + 1] == "=https"
        if parsed.hostname == "api.github.com":
            tag = parsed.path.removeprefix("/repos/USA-RedDragon/relift/releases/tags/")
            assert "/" not in tag
            source = primary / f"{tag}.json"
            record(f"api:{tag}")
        else:
            assert parsed.hostname == "github.com"
            name = parsed.path.removeprefix("/USA-RedDragon/relift/releases/download/")
            source = (primary / name).resolve()
            assert source.is_relative_to(primary)
            record(f"primary:{name}")
        shutil.copyfile(source, args[args.index("--output") + 1])
else:
    assert mode == "cargo"
    assert not any(os.environ.get(key) for key in ("AWS_ACCESS_KEY_ID", "AWS_SECRET_ACCESS_KEY",
                   "R2_ACCESS_KEY_ID", "R2_SECRET_ACCESS_KEY", "MANIFEST_SIGNING_KEY", "GH_TOKEN"))
    forwarded = args[args.index("--") + 1:]
    [target] = [Path(value) for value in forwarded]
    members = sorted(p.name for p in target.iterdir()) if target.is_dir() else [target.name]
    record("scan:" + ",".join(members))
    if os.environ.get("BREAK_SCAN"):
        sys.exit(1)
    executable = os.environ.get("SCANNER")
    if executable is None:
        executable = os.environ["REAL_CARGO"]
        forwarded = args
    os.execv(executable, [executable, *forwarded])
'''


if __name__ == "__main__":
    unittest.main()
