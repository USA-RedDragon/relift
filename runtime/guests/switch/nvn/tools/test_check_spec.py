#!/usr/bin/env python3
"""Negative control: a store one call below a non-NVN worker dependency."""
import contextlib
import io
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import check_spec


class ExternalHelperTest(unittest.TestCase):
    def test_clock_callee_write(self):
        clock = check_spec.ROOT / 'core/log.c'
        source = clock.read_text()
        entry = 'uint64_t rl_clock_ns(void)\n{'
        self.assertEqual(source.count(entry), 1)
        helper = ('static volatile unsigned review_calls;\n'
                  'static void review_outer(void) { review_calls++; }\n')
        compile_ir = check_spec.compile_ir
        errors = io.StringIO()
        with tempfile.TemporaryDirectory() as directory:
            changed = Path(directory) / clock.name
            changed.write_text(source.replace(entry, helper + entry + '\n    review_outer();'))

            def inject(path):
                return compile_ir(changed if path == clock else path)

            with patch.object(check_spec, 'compile_ir', inject), contextlib.redirect_stdout(io.StringIO()), \
                    contextlib.redirect_stderr(errors):
                result = check_spec.main()
        self.assertEqual(result, 1)
        self.assertIn('review_outer: unguarded global @review_calls', errors.getvalue())


if __name__ == '__main__':
    unittest.main()
