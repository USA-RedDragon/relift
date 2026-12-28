import hashlib
import pathlib
import runpy
import tempfile
import unittest
import zipfile
from unittest import mock


DEVTESTS = pathlib.Path(__file__).resolve().parents[2] / "runtime/guests/gb/devtests"


class RustyboiManifestTest(unittest.TestCase):
    def load(self, rows, **selector):
        self.assertTrue((DEVTESTS / "ci_rustyboi_manifest.py").is_file(), "Rustyboi manifest importer is missing")
        load = runpy.run_path(str(DEVTESTS / "ci_rustyboi_manifest.py"))["selected_cases"]
        return load([dict(suite="mooneye", name=r"mooneye-test-suite/acceptance/probe\.gb", expect=1) | selector],
                    lambda suite: rows)

    def test_manifest_supplies_hardware_and_oracle(self):
        rows = (
            "mooneye-test-suite/acceptance/probe.gb|dmg|mooneye|"
            "gb-test-roms/mooneye-test-suite/acceptance/probe.gb|rev=dmg0\n"
            "mooneye-test-suite/acceptance/probe.gb|cgb|mooneye|"
            "gb-test-roms/mooneye-test-suite/acceptance/probe.gb\n"
            "mooneye-test-suite/acceptance/not_selected.gb|cgb|unknown|ignored\n"
        )
        self.assertEqual(self.load(rows, hardware=["dmg0"]), [{
            "id": "mooneye:mooneye-test-suite/acceptance/probe.gb:dmg:dmg0",
            "mode": "dmg", "hardware": "dmg0", "marker": 64, "protocol": "mooneye",
            "rom": "mooneye-test-suite/acceptance/probe.gb", "timeout_frames": 3560,
            "timeout_cycles": 249997440,
        }])

    def test_wilbertpol_marker_reaches_case_spec(self):
        name = "mooneye-test-suite-wilbertpol/acceptance/timer/timer_if.gb"
        rows = f"{name}|cgb|mooneye_ed|gb-test-roms/{name}\n"
        case, = self.load(rows, suite="mooneye_wilbertpol", name=name.replace(".", r"\."))
        self.assertEqual((case["protocol"], case["marker"]), ("mooneye_ed", 0xED))
        spec = runpy.run_path(str(DEVTESTS / "ci_corpus.py"))["spec"](case, ".")
        self.assertIn("protocol=mooneye_ed\n", spec)
        self.assertIn("marker=0xed\n", spec)

    def test_absent_selection_fails(self):
        with self.assertRaisesRegex(ValueError, "expected 1.*selected 0"):
            self.load("")

    def test_duplicate_selection_fails(self):
        row = ("mooneye-test-suite/acceptance/probe.gb|dmg|mooneye|"
               "gb-test-roms/mooneye-test-suite/acceptance/probe.gb\n")
        with self.assertRaisesRegex(ValueError, "duplicate case"):
            self.load(row * 2, expect=2)

    def test_selected_firmware_option_fails(self):
        row = ("mooneye-test-suite/acceptance/probe.gb|dmg|mooneye|"
               "gb-test-roms/mooneye-test-suite/acceptance/probe.gb|real-bios=true\n")
        with self.assertRaisesRegex(ValueError, "unsupported options"):
            self.load(row)

    def test_selected_outside_allowed_rom_tree_fails(self):
        row = "mooneye-test-suite/acceptance/probe.gb|dmg|mooneye|gb-test-roms/../dmg_boot.gb\n"
        with self.assertRaisesRegex(ValueError, "not a permitted ROM"):
            self.load(row)

    def test_asset_fetch_extracts_only_selected_members(self):
        fetch = runpy.run_path(str(DEVTESTS / "ci_corpus.py"))["fetch"]
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            archive, roms = root / "fixture.zip", root / "out"
            allowed = "mooneye-test-suite/acceptance/probe.gb"
            with zipfile.ZipFile(archive, "w") as z:
                z.writestr(allowed, b"chosen")
                z.writestr("unselected.gb", b"unselected")
            digest = hashlib.sha256(archive.read_bytes()).hexdigest()
            with mock.patch.dict(fetch.__globals__, RELEASE=archive.as_uri(), RELEASE_SHA256=digest):
                fetch(roms, [allowed])
            self.assertEqual((roms / allowed).read_bytes(), b"chosen")
            self.assertEqual([p.relative_to(roms).as_posix() for p in roms.rglob("*") if p.is_file()], [allowed])


if __name__ == "__main__":
    unittest.main()
