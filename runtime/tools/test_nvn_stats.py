import contextlib
import io
from pathlib import Path
import tempfile
import unittest

import nvn_stats


class NotesTest(unittest.TestCase):
    def test_notes_are_listed_only_in_full_report(self):
        with tempfile.TemporaryDirectory() as tmp:
            a, b = Path(tmp) / "a.tsv", Path(tmp) / "b.tsv"
            note = "note\tprogram.builder.linkage\t"
            a.write_text(note + "1\n", encoding="utf-8")
            b.write_text(note + "2\n", encoding="utf-8")
            args = [f"a={a}", f"b={b}"]
            for flags, expected in (([], False), (["--all"], True)):
                with contextlib.redirect_stdout(io.StringIO()) as output:
                    self.assertEqual(nvn_stats.main(args + flags), 0)
                row = note + "count\t1\t2\n"
                self.assertEqual(row in output.getvalue(), expected)


if __name__ == "__main__":
    unittest.main()
