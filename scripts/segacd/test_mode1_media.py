import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import unittest

from mode1_calls import Program
from mode1_probe import REPORT_AT, stage_inputs
from test_mode1_cd_calls import authored_firmware


class Mode1Media(unittest.TestCase):
    def setUp(self):
        self.scratch = tempfile.TemporaryDirectory(prefix="segacd-authored-media-")
        self.addCleanup(self.scratch.cleanup)
        self.root = Path(self.scratch.name)
        self.cli = os.environ["SEGACD_TEST_RELIFT"]
        self.cache = self.root / "cache"
        firmware = self.root / "authored-firmware.bin"
        firmware.write_bytes(authored_firmware({}))
        p = Program()
        for i, value in enumerate((0x0200, 4, 0, 0, 9)):
            p.emit(0x31FC, value, 0x8042 + 2 * i)
        for i, at in enumerate((0x8038, 0x803A, 0x803C), 1):
            p.emit(0x31F8, at, 0x8020 + 2 * i)
        p.status(0x539A)
        p.emit(0x60FE)
        self.project = stage_inputs(self.root, firmware, p.finish(guarded_backup=False))
        self.manifest = self.project / "relift.toml"
        self.no_disc = self.manifest.read_text()
        self.data = self.project / "payload.iso"
        self.data.write_bytes(bytes(range(256)) * 32)
        audio = self.project / "quiet.raw"
        audio.write_bytes(bytes(2352 * 4))
        self.cue = self.project / "data-and-silence.cue"
        self.cue.write_text('FILE "payload.iso" BINARY\n TRACK 01 MODE1/2048\n INDEX 01 00:00:00\n'
                            'FILE "quiet.raw" BINARY\n TRACK 02 AUDIO\n INDEX 01 00:00:00\n')
        self.env = dict(os.environ, RELIFT_VIDEO="headless", XDG_CONFIG_HOME=str(self.root / "config"),
                        XDG_DATA_HOME=str(self.root / "data"), XDG_STATE_HOME=str(self.root / "state"),
                        XDG_CACHE_HOME=str(self.root / "runtime-cache"))

    def configure(self, disc):
        self.manifest.write_text(self.no_disc + f'disc = "{disc.name}"\n')

    def invoke(self, *args, cli=None, cwd=None):
        return subprocess.run([cli or self.cli, "--cache-dir", str(self.cache), "-j", "4", *args],
                              cwd=cwd or self.project, env=self.env, capture_output=True, timeout=160, check=False)

    def probe(self, cli=None):
        result = self.invoke("build", cli=cli)
        self.assertEqual(result.returncode, 0, "Mode 1 build failed")
        exe = self.cache / "projects/probe/build/host/probe"
        result = subprocess.run([str(exe), "--headless", "--frames", "300", "--dump-ram", "ram.bin",
                                 "--save", "scratch-save.bin"], cwd=self.project, env=self.env,
                                capture_output=True, timeout=160, check=False)
        self.assertEqual(result.returncode, 0, "Mode 1 run failed")
        ram = (self.project / "ram.bin").read_bytes()
        return struct.unpack_from(">4H", ram, REPORT_AT)

    def test_authored_disc_mounts_without_a_boot_header(self):
        self.configure(self.cue)
        before = self.manifest.read_bytes()
        result = self.invoke("import", "--guest", "segacd", str(self.cue))
        self.assertEqual(result.returncode, 0, "Mode 1 import rejected authored data/audio media")
        self.assertEqual(self.manifest.read_bytes(), before)
        self.assertEqual(self.probe(), (0x539A, 0x0904, 1, 2))
        out = self.cache / "projects/probe/build/host"
        packs = list(out.glob("segacd-*.sectors"))
        self.assertEqual(len(packs), 1)
        packed = packs[0].read_bytes()
        self.assertEqual(len(packed), 8 * (2352 + 97))
        self.assertTrue(packed[16:2064] == self.data.read_bytes()[:2048])
        plain = self.root / "ordinary-import"
        plain.mkdir()
        result = self.invoke("import", "--guest", "segacd", str(self.cue), cwd=plain)
        self.assertNotEqual(result.returncode, 0, "ordinary disc import accepted a medium without a boot header")
        self.assertFalse((plain / "relift.toml").exists())

    def test_mismatched_media_and_wrong_pin(self):
        for target in (None, self.data):
            if target:
                self.configure(target)
            result = self.invoke("import", "--guest", "segacd", str(self.cue))
            self.assertNotEqual(result.returncode, 0)
            self.assertIn(b"Sega CD Mode 1 media: configure game.disc to match the import input",
                          result.stderr + result.stdout)
        self.configure(self.cue)
        self.manifest.write_text(self.manifest.read_text() + 'disc_sha256 = "' + '0' * 64 + '"\n')
        result = self.invoke("import", str(self.cue))
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(b"Sega CD Mode 1 media: Sega CD disc does not match game.disc_sha256",
                      result.stderr + result.stdout)

    def test_bad_media_is_rejected_at_import(self):
        missing = self.project / "missing.cue"
        malformed = self.project / "malformed.cue"
        malformed.write_text("not a cue sheet\n")
        over_limit = self.project / "over-limit.iso"
        with over_limit.open("wb") as stream:
            stream.truncate(450001 * 2048)
        for media in (missing, malformed, over_limit):
            with self.subTest(case=media.stem):
                self.configure(media)
                result = self.invoke("import", "--guest", "segacd", str(media))
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(b"Sega CD Mode 1 media:", result.stderr + result.stdout)
                self.assertFalse((self.cache / "projects/probe/build").exists())

    def test_no_media_emission_and_live_cdd_match_base(self):
        baseline = os.environ["SEGACD_TEST_BASE_RELIFT"]
        expect = (0x539A, 0x0B04, 0x0905, 0x0905)
        self.assertEqual(self.probe(baseline), expect)
        paths = self.cache / "projects/probe/build/host/c"
        before = {p.relative_to(paths): p.read_bytes() for p in paths.rglob("*") if p.is_file()}
        self.assertTrue(before, "expected lifted source files")
        shutil.rmtree(self.cache)
        self.assertEqual(self.probe(), expect)
        after = {p.relative_to(paths): p.read_bytes() for p in paths.rglob("*") if p.is_file()}
        self.assertTrue(before == after, "Mode 1 no-disc emitted source changed")


if __name__ == "__main__":
    unittest.main()
