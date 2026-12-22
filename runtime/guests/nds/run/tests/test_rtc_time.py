from pathlib import Path
import subprocess
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
RUNTIME = HERE.parents[3]


class ClockTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        scratch = tempfile.TemporaryDirectory(prefix="nds-rtc-")
        cls.addClassCleanup(scratch.cleanup)
        cls.binary = Path(scratch.name) / "probe"
        includes = ("core", "core/include", "cpus/arm32", "cpus/arm32/include",
                    "guests/nds", "guests/nds/run", "guests/nds/run/include")
        subprocess.run(["cc", "-std=c11", "-D_POSIX_C_SOURCE=200809L", "-ffunction-sections",
                        "-fdata-sections", "-Wl,--gc-sections", *("-I" + str(RUNTIME / p) for p in includes),
                        str(HERE / "rtc/probe.c"), "-o", str(cls.binary)], check=True)

    def test_oversized_month_reports_range_without_setting_clock(self):
        p = subprocess.run([str(self.binary), "2024-257-01 00:00:00"], text=True, capture_output=True, check=True)
        self.assertEqual(p.stdout, "")
        self.assertIn("rtc.time month", p.stderr)
        self.assertIn("1..12", p.stderr)

    def test_long_leading_zero_fields_are_valid(self):
        value = "0" * 100 + "2000-" + "0" * 100 + "2-" + "0" * 100 + "29 " + \
                "0" * 100 + "12:" + "0" * 100 + "34:" + "0" * 100 + "56"
        p = subprocess.run([str(self.binary), value], text=True, capture_output=True, check=True)
        self.assertEqual(p.stdout, "2000-2-29 12:34:56\n")
        self.assertEqual(p.stderr, "")

    def test_valid_boundaries_and_leap_date(self):
        for value, expected in (("2000-01-01 00:00:00", "2000-1-1 0:0:0\n"),
                                ("2099-12-31 23:59:59", "2099-12-31 23:59:59\n"),
                                ("2000-02-29 12:34:56", "2000-2-29 12:34:56\n")):
            with self.subTest(value=value):
                p = subprocess.run([str(self.binary), value], text=True, capture_output=True, check=True)
                self.assertEqual(p.stdout, expected)
                self.assertEqual(p.stderr, "")

    def test_invalid_fields_report_name_and_range(self):
        cases = (("1999-01-01 00:00:00", "year", "2000..2099"),
                 ("2100-01-01 00:00:00", "year", "2000..2099"),
                 ("2024-00-01 00:00:00", "month", "1..12"),
                 ("2024-01-00 00:00:00", "day", "1..31"),
                 ("2024-01-01 24:00:00", "hour", "0..23"),
                 ("2024-01-01 00:60:00", "minute", "0..59"),
                 ("2024-01-01 00:00:60", "second", "0..59"),
                 ("2024-01-01 00:00:9999999999999999999999999999999999999999", "second", "0..59"),
                 ("2024-01-01 00:00:01junk", "second", "0..59"),
                 ("2023-02-29 00:00:00", "day", "1..28"),
                 ("2024-04-31 00:00:00", "day", "1..30"))
        for value, field, limits in cases:
            with self.subTest(value=value):
                p = subprocess.run([str(self.binary), value], text=True, capture_output=True, check=True)
                self.assertEqual(p.stdout, "")
                self.assertIn("rtc.time " + field, p.stderr)
                self.assertIn(limits, p.stderr)

    def test_empty_setting_uses_host_time(self):
        p = subprocess.run([str(self.binary), ""], text=True, capture_output=True, check=True)
        self.assertRegex(p.stdout, r"^\d+-\d+-\d+ \d+:\d+:\d+\n$")
        self.assertEqual(p.stderr, "")


if __name__ == "__main__":
    unittest.main()
