"""Exercise the standalone helper on generated archives, without any SDK files."""

import hashlib
import lzma
from pathlib import Path
import plistlib
import shutil
import stat
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib

HELPER = Path(__file__).with_name("apple_sdk.py")


def sdk(platform):
    return f"./Xcode.app/Contents/Developer/Platforms/{platform}.platform/Developer/SDKs/{platform}.sdk/"


def entry(name, data=b"", mode=stat.S_IFREG):
    name = name.encode() + b"\0"
    header = f"070707000000000001{mode:06o}00000000000000000100000000000000000{len(name):06o}{len(data):011o}"
    return header.encode() + name + data


def xip(records):
    raw = b"".join(records) + entry("TRAILER!!!")
    payload = bytearray(struct.pack(">4sQ", b"pbzx", 512))
    for start in range(0, len(raw), 512):
        chunk = raw[start : start + 512]
        packed = lzma.compress(chunk) if start == 0 else chunk
        payload.extend(struct.pack(">QQ", len(chunk), len(packed)) + packed)
    xml = (
        "<xar><toc><file><name>Content</name><data><offset>3</offset>"
        f"<length>{len(payload)}</length><archived-checksum style='sha1'>"
        f"{hashlib.sha1(payload).hexdigest()}</archived-checksum>"
        "</data></file></toc></xar>"
    ).encode()
    toc = zlib.compress(xml)
    return struct.pack(">4sHHQQI", b"xar!", 28, 1, len(toc), len(xml), 1) + toc + b"pad" + payload


def dmg(root, tree):
    """Wrap the HFS+ partition of a tiny hybrid ISO in a single-run UDIF."""
    iso = root / "image.iso"
    subprocess.run(
        ["xorriso", "-as", "mkisofs", "-hfsplus", "-o", iso, tree], check=True, capture_output=True
    )
    image = iso.read_bytes()
    apm = image.index(b"Apple_HFS") - 48
    start, sectors = struct.unpack_from(">II", image, apm + 8)
    partition = image[start * 512 : (start + sectors) * 512]
    assert partition[1024:1026] == b"H+"
    packed = zlib.compress(partition)
    table = bytearray(204)
    struct.pack_into(">4sIQQ", table, 0, b"mish", 1, 0, sectors)
    struct.pack_into(">I", table, 200, 2)
    table += struct.pack(">IIQQQQ", 0x80000005, 0, 0, sectors, 0, len(packed))
    table += struct.pack(">IIQQQQ", 0xFFFFFFFF, 0, sectors, 0, len(packed), 0)
    block = {"Name": "Volume (Apple_HFS : 1)", "ID": "0", "Data": bytes(table)}
    xml = plistlib.dumps({"resource-fork": {"blkx": [block]}})
    footer = bytearray(512)
    struct.pack_into(">4sIIIQQQ", footer, 0, b"koly", 4, 512, 1, 0, 0, len(packed))
    struct.pack_into(">II", footer, 56, 1, 1)
    struct.pack_into(">QQ", footer, 216, len(packed), len(xml))
    struct.pack_into(">IQ", footer, 488, 1, sectors)
    return packed + xml + footer, partition


class Extract(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory(dir=Path.cwd())
        self.addCleanup(scratch.cleanup)
        self.root = Path(scratch.name)
        self.source = self.root / "input.xip"
        self.dest = self.root / "chosen.sdk"

    def extract(self, platform="MacOSX"):
        return subprocess.run(
            [sys.executable, "-I", HELPER, self.source, platform, self.dest], capture_output=True, text=True
        )

    @unittest.skipUnless(
        shutil.which("xorriso") and (shutil.which("7z") or shutil.which("7zz")),
        "DMG integration needs xorriso and 7-Zip",
    )
    def test_hfs_dmg(self):
        tree = self.root / "tree"
        folder = tree / sdk("iPhoneOS")
        (folder / "usr/lib").mkdir(parents=True)
        (folder / "libs").symlink_to("usr/lib")
        (folder / "usr/lib/example.tbd").write_bytes(b"library")
        (folder / "SDKSettings.plist").write_bytes(b"settings")
        (tree / "other").write_bytes(b"not an SDK")
        self.source = self.root / "Xcode test.dmg"
        image, partition = dmg(self.root, tree)
        self.source.write_bytes(partition)
        self.assertNotEqual(self.extract("iPhoneOS").returncode, 0)
        self.assertFalse(self.dest.exists())
        self.source.write_bytes(image)
        result = self.extract("iPhoneOS")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual((self.dest / "libs/example.tbd").read_bytes(), b"library")
        self.assertEqual((self.dest / "SDKSettings.plist").read_bytes(), b"settings")
        self.assertFalse((self.dest / "other").exists())

    @unittest.skipIf(sys.platform == "win32", "NTFS reserves colons")
    def test_posix_manual_page(self):
        path = "usr/share/man/man3/Module::Name.3pm"
        self.source.write_bytes(xip([entry(sdk("MacOSX") + path, b"manual")]))
        result = self.extract()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual((self.dest / path).read_bytes(), b"manual")

    def test_framework_links_survive(self):
        base = sdk("MacOSX")
        self.source.write_bytes(
            xip(
                [
                    entry(base + "Headers", b"Versions/Current/Headers", stat.S_IFLNK),
                    entry(base + "Versions/Current", b"A", stat.S_IFLNK),
                    entry(base + "Versions/A/Headers/api.h", b"api"),
                    entry(base + "usr/include/api.h", b"../../Headers/api.h", stat.S_IFLNK),
                ]
            )
        )
        result = self.extract()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertTrue((self.dest / "Headers").is_symlink())
        self.assertEqual((self.dest / "usr/include/api.h").read_bytes(), b"api")

    def test_xip_deduplicates_across_platforms(self):
        data = b"typedef int sample_type;\n"
        placeholder = b"NULLcanary".ljust(len(data), b"\0")
        first = entry(sdk("iPhoneSimulator") + "usr/include/stdio.h", data)
        second = entry(sdk("MacOSX") + "usr/include/stdio.h", placeholder)
        linked = [item[:36] + b"000002" + item[42:] for item in (first, second)]
        self.source.write_bytes(xip(linked))
        result = self.extract()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual((self.dest / "usr/include/stdio.h").read_bytes(), data)

    def test_reject_unsafe_sdk_prefix(self):
        for prefix in ("/absolute/", "../"):
            with self.subTest(prefix=prefix):
                self.source.write_bytes(xip([entry(prefix + sdk("MacOSX")[2:] + "api.h")]))
                self.assertNotEqual(self.extract().returncode, 0)
                self.assertFalse(self.dest.exists())

    def test_reject_unsafe_entries_without_leaving_partial_tree(self):
        base = sdk("MacOSX")
        for records in [
            [entry(base + "../escaped")],
            [entry(base + "/absolute")],
            [entry(base + "bad", b"/outside", stat.S_IFLNK)],
            [entry(base + "bad", b"../escaped", stat.S_IFLNK)],
            [
                entry(base + "sub/back", b"..", stat.S_IFLNK),
                entry(base + "bad", b"sub/back/../escaped", stat.S_IFLNK),
            ],
            [entry(base + "link", b"real", stat.S_IFLNK), entry(base + "link/file")],
            [entry(base + "special", mode=stat.S_IFIFO)],
        ]:
            with self.subTest(records=records):
                self.source.write_bytes(xip([entry(base + "good", b"data"), *records]))
                self.assertNotEqual(self.extract().returncode, 0)
                self.assertFalse(self.dest.exists())
                self.assertFalse((self.root / "escaped").exists())

    def test_select_one_sdk_across_pbzx_boundaries(self):
        base = sdk("iPhoneSimulator")
        self.source.write_bytes(
            xip(
                [
                    entry(sdk("iPhoneOS") + "other", b"device"),
                    entry(base + "SDKSettings.plist", b"settings"),
                    entry(base + "usr/include/api.h", b"abc" * 500),
                ]
            )
        )
        result = self.extract("iPhoneSimulator")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertFalse((self.dest / "other").exists())
        self.assertEqual((self.dest / "usr/include/api.h").read_bytes(), b"abc" * 500)

    def test_refuse_existing_destination(self):
        self.source.write_bytes(xip([entry(sdk("MacOSX") + "api.h", b"new")]))
        self.dest.mkdir()
        (self.dest / "api.h").write_bytes(b"old")
        self.assertNotEqual(self.extract().returncode, 0)
        self.assertEqual((self.dest / "api.h").read_bytes(), b"old")

    def test_corrupt_content(self):
        payload = xip([entry(sdk("MacOSX") + "file", b"a" * 1000 + b"marker")])
        damaged = payload.replace(b"marker", b"change")
        self.assertNotEqual(damaged, payload)
        self.source.write_bytes(damaged)
        result = self.extract()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("checksum", result.stderr)
        self.assertFalse(self.dest.exists())

    def test_missing_sdk(self):
        self.source.write_bytes(xip([entry(sdk("iPhoneOS") + "api.h")]))
        result = self.extract()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("no MacOSX SDK", result.stderr)
        self.assertFalse(self.dest.exists())


if __name__ == "__main__":
    unittest.main()
