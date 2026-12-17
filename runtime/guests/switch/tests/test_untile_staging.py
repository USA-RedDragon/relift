"""Check the GPU untile oracle's mapped-memory boundary without a GPU."""

import re
import unittest
from pathlib import Path


class UntileStaging(unittest.TestCase):
    def test_only_bulk_transfers_touch_mapped_memory(self):
        source = (Path(__file__).resolve().parents[1] / "nvn/nvn_untile.c").read_text()
        for name, buffers in (("check_case", {"in", "out", "lin"}),
                              ("check_packed_case", {"in", "lin"}),
                              ("check_depth_case", {"in", "out", "lin"})):
            with self.subTest(case=name):
                body = source.split(f"static bool {name}(", 1)[1].split("\n}", 1)[0]
                touched = set()
                for line in body.splitlines():
                    if not (maps := re.findall(r"\b(in|out|lin)\.map\b", line)):
                        continue
                    self.assertEqual(len(maps), 1, line)
                    mapped = maps[0]
                    if mapped == "in":
                        self.assertRegex(line, r"\bmemcpy\(in\.map, \w+, d\.size\);")
                    elif mapped == "out" and "memset" in line:
                        self.assertRegex(line, r"\bmemset\(out\.map, 0, d\.size\);")
                        continue
                    else:
                        self.assertRegex(line, rf"\bmemcpy\(\w+, {mapped}\.map, [^;]+\);")
                    touched.add(mapped)
                self.assertEqual(touched, buffers)


if __name__ == "__main__":
    unittest.main()
