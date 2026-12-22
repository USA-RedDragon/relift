from dataclasses import replace
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
import xml.etree.ElementTree as ET

import android_toolchain_pins as pins


SCRIPT = Path(__file__).with_name("android_toolchain_pins.py")


def run_tool(*args):
    return subprocess.run([sys.executable, "-B", str(SCRIPT), *args], capture_output=True, text=True)


class AndroidToolchainPlanTests(unittest.TestCase):
    def test_plan_requires_human_license_review_and_verified_google_pins(self):
        result = run_tool("plan", "--host", "linux-x86_64")
        self.assertEqual(result.returncode, 0, result.stderr)
        plan = json.loads(result.stdout)
        self.assertEqual(plan["host"], "linux-x86_64")
        self.assertFalse(plan["download_ready"])
        self.assertEqual(plan["consent"]["status"], "user_review_and_acceptance_required")
        self.assertEqual(plan["consent"]["license_id"], "android-sdk-license")
        self.assertEqual(plan["consent"]["terms_url"], "https://developer.android.com/studio/terms")
        archives = plan["archives"]
        self.assertEqual([archive["package"] for archive in archives], [
            "cmdline-tools;20.0", "ndk;28.2.13676358", "build-tools;36.0.0",
            "platforms;android-36", "temurin-jdk;21.0.10+7",
        ])
        self.assertEqual([archive["sha256"] for archive in archives], [
            None, None, None, None,
            "ea3b9bd464d6dd253e9a7accf59f7ccd2a36e4aa69640b7251e3370caef896a4",
        ])
        self.assertEqual([archive["size"] for archive in archives], [
            172789259, 722261334, 63737259, 65878410, 207216881,
        ])
        self.assertEqual(plan["consent"]["packages"], [archive["package"] for archive in archives[:4]])
        self.assertTrue(all(archive["url"].startswith("https://dl.google.com/android/repository/")
                            for archive in archives[:4]))
        self.assertFalse(any("mirror" in archive for archive in archives))

    def test_unreviewed_architecture_does_not_inherit_linux_archives(self):
        result = run_tool("plan", "--host", "linux-aarch64")
        self.assertEqual(result.returncode, 2)
        self.assertIn("invalid choice", result.stderr)
        self.assertEqual(result.stdout, "")


class LocalArchiveTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.archive = Path(tmp.name) / "archive.zip"
        self.archive.write_bytes(b"hello")
        self.google = replace(pins.ARCHIVES[0], size=5, sha1="aaf4c61ddcc5e8a2dabede0f3b482cd9aea9434d")
        self.sha256 = "2cf24dba5fb0a30e26e83b2ac5b9e29e1b161e5c1fa7425e73043362938b9824"

    def test_google_bytes_produce_only_a_review_candidate(self):
        result = pins.verify_local(self.google, self.archive)
        self.assertEqual(result["status"], "candidate_requires_independent_review")
        self.assertEqual(result["sha256_candidate"], self.sha256)
        self.assertNotIn("sha256", result)
        self.assertFalse(result["download_ready"])

    def test_changed_google_bytes_do_not_produce_a_candidate(self):
        self.archive.write_bytes(b"HELLO")
        with self.assertRaisesRegex(ValueError, "SHA-1 mismatch"):
            pins.verify_local(self.google, self.archive)

    def test_tampered_archive_size_is_rejected(self):
        self.archive.write_bytes(b"hello world")
        with self.assertRaisesRegex(ValueError, "size mismatch"):
            pins.verify_local(self.google, self.archive)

    def test_publisher_sha256_can_verify_local_jdk_bytes(self):
        jdk = replace(pins.ARCHIVES[-1], size=5, sha256=self.sha256)
        result = pins.verify_local(jdk, self.archive)
        self.assertEqual(result["status"], "matches_pinned_sha256")
        self.assertEqual(result["sha256"], self.sha256)
        self.assertNotIn("sha256_candidate", result)

    def test_pinned_sha256_mismatch_cannot_be_replaced_by_sha1_match(self):
        google_with_pin = replace(self.google, sha256="0" * 64)
        with self.assertRaisesRegex(ValueError, "SHA-256 mismatch"):
            pins.verify_local(google_with_pin, self.archive)

    def test_cli_refuses_to_print_digest_for_wrong_artifact(self):
        result = run_tool("verify-local", "--host", "linux-x86_64", "--key", "ndk", str(self.archive))
        self.assertEqual(result.returncode, 2)
        self.assertIn("size mismatch", result.stderr)
        self.assertEqual(result.stdout, "")

    @unittest.skipUnless(hasattr(os, "mkfifo"), "requires POSIX FIFO")
    def test_non_regular_archive_is_rejected_without_blocking(self):
        self.archive.unlink()
        os.mkfifo(self.archive)
        result = subprocess.run([sys.executable, "-B", str(SCRIPT), "verify-local", "--host", "linux-x86_64",
                                 "--key", "ndk", str(self.archive)], capture_output=True, text=True, timeout=5)
        self.assertEqual(result.returncode, 2)
        self.assertIn("regular file", result.stderr)


class MetadataAuditTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.google = Path(tmp.name) / "repository.xml"
        self.jdk = Path(tmp.name) / "release.json"
        self.license = "Synthetic license text\n"
        self.license_sha256 = hashlib.sha256(self.license.encode()).hexdigest()
        self.xml = ET.Element("{http://schemas.android.com/sdk/android/repo/repository2/03}sdk-repository")
        ET.SubElement(self.xml, "license", id="android-sdk-license", type="text").text = self.license
        for archive in pins.ARCHIVES[:-1]:
            package = ET.SubElement(self.xml, "remotePackage", path=archive.package)
            revision = ET.SubElement(package, "revision")
            for field, value in zip(("major", "minor", "micro"), archive.revision.split(".")):
                ET.SubElement(revision, field).text = value
            ET.SubElement(package, "uses-license", ref="android-sdk-license")
            ET.SubElement(package, "channelRef", ref="channel-0")
            variants = ET.SubElement(package, "archives")
            sdk_archive = ET.SubElement(variants, "archive")
            if archive.key != "platform":
                ET.SubElement(sdk_archive, "host-os").text = "linux"
            complete = ET.SubElement(sdk_archive, "complete")
            ET.SubElement(complete, "size").text = str(archive.size)
            ET.SubElement(complete, "checksum", type="sha1").text = archive.sha1
            ET.SubElement(complete, "url").text = archive.url.rsplit("/", 1)[1]
            if archive.key != "platform":
                ET.SubElement(ET.SubElement(variants, "archive"), "host-os").text = "windows"
        jdk = pins.ARCHIVES[-1]
        self.release = {"tag_name": "jdk-21.0.10+7", "draft": False, "prerelease": False, "assets": [{
            "name": jdk.url.rsplit("/", 1)[1], "state": "uploaded", "size": jdk.size,
            "digest": "sha256:" + jdk.sha256, "browser_download_url": jdk.url,
        }]}

    def audit(self):
        ET.ElementTree(self.xml).write(self.google, encoding="utf-8")
        self.jdk.write_text(json.dumps(self.release), encoding="utf-8")
        return pins.audit_metadata(self.google, self.jdk, self.license_sha256)

    def test_audit_matches_exact_archives_without_authorizing_download(self):
        result = self.audit()
        self.assertEqual(result["matched_archives"], ["cmdline-tools", "ndk", "build-tools", "platform", "jdk"])
        self.assertFalse(result["download_ready"])

    def test_changed_license_cannot_be_reported_as_reviewed_pin(self):
        self.xml.find("license").text = "Changed terms\n"
        with self.assertRaisesRegex(ValueError, "license text mismatch"):
            self.audit()

    def test_duplicate_linux_archive_is_not_silently_selected(self):
        variants = self.xml.find("remotePackage/archives")
        ET.SubElement(ET.SubElement(variants, "archive"), "host-os").text = "linux"
        with self.assertRaisesRegex(ValueError, "expected one host archive"):
            self.audit()

    def test_unqualified_linux_build_tools_cannot_substitute_for_linux_entry(self):
        archive = self.xml.find("remotePackage[@path='build-tools;36.0.0']/archives/archive")
        archive.remove(archive.find("host-os"))
        with self.assertRaisesRegex(ValueError, "expected one host archive"):
            self.audit()

    def test_jdk_url_cannot_be_replaced_by_mirror(self):
        self.release["assets"][0]["browser_download_url"] = "https://example.invalid/jdk.tar.gz"
        with self.assertRaisesRegex(ValueError, "JDK archive metadata mismatch"):
            self.audit()


if __name__ == "__main__":
    unittest.main()
