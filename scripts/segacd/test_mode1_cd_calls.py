import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

SCRIPT = Path(__file__).with_name("mode1_probe.py")


def inert_calls(selectors, matched=False):
    tags = (0, 1, 2, 4, 5, 6, 8, 9, 10)
    route = [0x40E7]
    for selector, tag in zip(selectors, tags[:len(selectors)], strict=True):
        omit = (0x44DF, 0x0C40, selector, 0x4E75) if matched else (0x44DF, 0x4E75)
        tests = (0x0C40, selector, 0x6600 | (16 + 2 * len(omit)),
                 0x0C78, 0x6200 | tag, 0x8022, 0x6600 | (8 + 2 * len(omit)),
                 0x0C78, 0x1357, 0x8020, 0x6600 | (2 * len(omit)))
        route.extend((*tests, *omit))
    route.extend((0x44DF, 0x4EF8, 0x0300))
    return {0x5F22: (0x4EF9, 0, 0x1200), 0x1200: route}


def authored_firmware(handlers, *, segments=None):
    image = bytearray(0x20000)
    struct.pack_into(">4H", image, 0, 0x00FF, 0xFF00, 0, 0x0200)
    boot = [0x13FC, 2, 0xA1, 0x2001, 0x33FC, 0, 0xA1, 0x2002]
    sub = {
        0: (0, 0x5E00, 0, 0x0200),
        0x0200: (0x41F8, 0x6000, 0x2248, 0xD3E8, 0x0018, 0xD2D1, 0x4E91, 0x60FE),
        0x0300: (*[word for selector, address in handlers for word in (0x0C40, selector, 0x6604, 0x4EF8, address)],
                 0x0C40, 0x81, 0x6604, 0x4EF8, 0x03F0, 0x4E75),
        0x03F0: (0x41F8, 0x7D00, 0x4E75),
        0x5F22: (0x4EF9, 0, 0x0300),
    }
    sub.update(segments or {})
    sub.update({address: body for (_, address), body in handlers.items()})
    for address, segment in sub.items():
        for index, word in enumerate(segment):
            boot.extend((0x33FC, word, 2, address + index * 2))
    boot.extend((0x13FC, 1, 0xA1, 0x2001, 0x60FE))
    struct.pack_into(f">{len(boot)}H", image, 0x0200, *boot)
    return image


def authored_led_firmware(skip_hardware):
    write = (0x31FC, 0x7DF0) if skip_hardware else (0x11FC, 0x8000)
    return authored_firmware({(0x95, 0x0340): (0x31C1, 0x7D02, 0x0C41, 1, 0x6606, write[0], 2, write[1],
                                                0x0C41, 2, 0x6606, write[0], 3, write[1], 0x4E75)})


def authored_fader_firmware(skip_limit):
    if skip_limit == 'ignore':
        return authored_firmware({(0x85, 0x0400): (0x0C41, 0x8200, 0x6608, 0x31FC, 0x0200, 0x7D18, 0x4E75,
                                                   0x0C41, 0x0300, 0x6706, 0xE949, 0x31C1, 0x7D1A, 0x4E75)})
    segments = inert_calls((0x85,), matched=skip_limit == 'matched') if skip_limit in ('inert', 'matched') else {}
    limit = (0x4E71, 0x4E71) if skip_limit is True else (0x323C, 0x0200)
    return authored_firmware({(0x85, 0x0340): (0x0C41, 0x8200, 0x6608, 0x31FC, 0x0200, 0x7D18, 0x4E75,
                                                0x0C41, 0x0300, 0x6604, *limit, 0xE949, 0x31C1, 0x7D1A, 0x4E75)}, segments=segments)


def drive_command(command):
    return tuple(word for offset, value in enumerate((command << 8, 0, 0, 0, 15 - command))
                 for word in (0x31FC, value, 0x8042 + 2 * offset))


def authored_drive_firmware(omit_command):
    request = (0x31FC, 1, 0x7D20, 0x31FC, 0, 0x7D22, 0x31FC, 4, 0x8036)
    request += (0x4E71,) * 15 if omit_command is True else drive_command(13)
    segments = {}
    if omit_command in ('inert', 'matched'):
        segments = inert_calls((0x0A, 0x81), matched=omit_command == 'matched')
    idle = drive_command(0)
    cdbchk = (0x4A78, 0x7D20, 0x6730, 0x4A78, 0x7D22, 0x660C,
              0x31FC, 1, 0x7D22, 0x003C, 1, 0x4E75,
              *idle, 0x023C, 0xFE, 0x4E75)
    cdbstat = (0x4A78, 0x7D20, 0x6726, *idle, 0x11FC, 5, 0x7D04, 0x6006,
               0x11FC, 9, 0x7D04, 0x41F8, 0x7D00, 0x4E75)
    if omit_command == 'pointer':
        cdbstat = (*cdbstat[:-3], 0x4A78, 0x7D20, 0x6604, 0x41F8, 0x7D00, 0x4E75)
        request += (0x41F8, 0x7D00)
    if omit_command == 'refresh':
        request = (0x4A78, 0x7D24, 0x6602, 0x4E75, *request)
        cdbstat = (0x31FC, 1, 0x7D24, *cdbstat)
    return authored_firmware({(0x0A, 0x0400): (*request, 0x4E75), (0x80, 0x0500): cdbchk,
                              (0x81, 0x0600): cdbstat}, segments=segments)


def authored_ramp_firmware(jump_to_target):
    fdrset = (0x31FC, 0x0400, 0x7D18, 0x31FC, 0x1000, 0x7D1A, 0x4E75)
    change = (0x0C41, 0x0400, 0x6708, 0x31FC, 1, 0x7D20, 0x4E75,
              0x31FC, 0, 0x7D20, 0x31FC, 0x0800, 0x7D1A, 0x4E75)
    mid = 0x2000 if jump_to_target else 0x1800
    status = (0x0C78, 1, 0x7D20, 0x660E, 0x31FC, mid, 0x7D1A, 0x31FC, 2, 0x7D20, 0x6010,
              0x0C78, 2, 0x7D20, 0x6608, 0x31FC, 0x2000, 0x7D1A, 0x4E71,
              0x41F8, 0x7D00, 0x4E75)
    return authored_firmware({(0x85, 0x0400): fdrset, (0x86, 0x0500): change, (0x81, 0x0600): status})


class DiscIndependentReport(unittest.TestCase):
    def probe(self, case, *args):
        return subprocess.run([sys.executable, str(SCRIPT), "--cd-bios", "--case", case, *args],
                              capture_output=True, check=False)

    def test_selected_call_with_no_firmware(self):
        for case in ("LEDSET", "FDRSET", "DRVOPEN", "CDBCHK", "CDBSTAT", "FDRCHG"):
            with self.subTest(case=case):
                out = self.probe(case)
                self.assertEqual((out.returncode, out.stdout, out.stderr), (2, f"{case}\tnot run: no firmware\n".encode(), b""))

    def test_drive_group_requires_a_genuine_tray_transition(self):
        relift = os.environ["SEGACD_TEST_RELIFT"]
        names = ("DRVOPEN", "CDBCHK", "CDBSTAT")
        args = [part for name in names for part in ("--case", name)]
        with tempfile.TemporaryDirectory() as scratch:
            image = Path(scratch) / "authored-drive.bin"
            for omit_command, verdict, code in ((False, "pass", 0), (True, "fail", 1)):
                with self.subTest(omit_command=omit_command):
                    image.write_bytes(authored_drive_firmware(omit_command))
                    out = self.probe(names[0], *args, "--relift", relift, str(image))
                    self.assertEqual((out.returncode, out.stderr), (code, b""))
                    self.assertEqual(out.stdout.decode().splitlines(), [f"{name}\t{verdict}" for name in names])

    def test_drive_omissions(self):
        with tempfile.TemporaryDirectory() as scratch:
            image = Path(scratch) / 'authored.bin'
            for mutation, names, expected in (('inert', ('DRVOPEN', 'CDBSTAT'), 'fail'),
                                              ('matched', ('DRVOPEN', 'CDBSTAT'), 'fail'),
                                              ('refresh', ('DRVOPEN',), 'pass'),
                                              ('pointer', ('CDBSTAT',), 'fail')):
                with self.subTest(mutation=mutation):
                    image.write_bytes(authored_drive_firmware(mutation))
                    args = [part for name in names[1:] for part in ('--case', name)]
                    out = self.probe(names[0], *args, '--relift', os.environ['SEGACD_TEST_RELIFT'], str(image))
                    self.assertEqual(out.stdout.decode().splitlines(), [f'{name}\t{expected}' for name in names])
                    self.assertEqual((out.returncode, out.stderr), (int(expected == 'fail'), b''))

    def test_fader_ramp_rejects_immediate_final_volume(self):
        relift = os.environ["SEGACD_TEST_RELIFT"]
        with tempfile.TemporaryDirectory() as scratch:
            image = Path(scratch) / "authored-ramp.bin"
            for jump, verdict, code in ((False, "pass", 0), (True, "fail", 1)):
                with self.subTest(jump=jump):
                    image.write_bytes(authored_ramp_firmware(jump))
                    out = self.probe("FDRCHG", "--relift", relift, str(image))
                    self.assertEqual((out.returncode, out.stdout, out.stderr), (code, f"FDRCHG\t{verdict}\n".encode(), b""))

    def test_fader_checks_master_limit_when_setting_volume(self):
        relift = os.environ["SEGACD_TEST_RELIFT"]
        with tempfile.TemporaryDirectory() as scratch:
            image = Path(scratch) / "authored-fader.bin"
            for skip_limit, outcome, exit_code in ((False, "pass", 0), (True, "fail", 1), ('ignore', 'fail', 1),
                                                    ('inert', 'fail', 1), ('matched', 'fail', 1)):
                with self.subTest(skip_limit=skip_limit):
                    image.write_bytes(authored_fader_firmware(skip_limit))
                    out = self.probe("FDRSET", "--relift", relift, str(image))
                    self.assertEqual((out.returncode, out.stdout, out.stderr),
                                     (exit_code, f"FDRSET\t{outcome}\n".encode(), b""))

    def test_led_reads_hardware_not_only_software_mode(self):
        relift = os.environ["SEGACD_TEST_RELIFT"]
        with tempfile.TemporaryDirectory() as scratch:
            image = Path(scratch) / "authored-led.bin"
            for skip_hardware, outcome, exit_code in ((False, "pass", 0), (True, "fail", 1)):
                with self.subTest(skip_hardware=skip_hardware):
                    image.write_bytes(authored_led_firmware(skip_hardware))
                    out = subprocess.run(
                        [sys.executable, str(SCRIPT), "--cd-bios", "--case", "LEDSET", "--relift", relift, str(image)],
                        capture_output=True, check=False,
                    )
                    self.assertEqual(out.stderr, b"")
                    self.assertEqual(out.stdout, f"LEDSET\t{outcome}\n".encode())
                    self.assertEqual(out.returncode, exit_code)


if __name__ == "__main__":
    unittest.main()
