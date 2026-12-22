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
    def test_compiler_identity(self):
        for zig, clang in [('0.17.0', 'clang version 22.1.8'), ('0.17.1', 'clang version 23.1.1')]:
            with patch.object(check_spec.subprocess, 'check_output', side_effect=[zig, clang]), \
                    self.assertRaisesRegex(SystemExit, 'requires Zig 0.17.1 with clang 22.1.8'):
                check_spec.main()

    def test_worker_cold_flag_reads_under_init_lock(self):
        ir = check_spec.compile_ir(check_spec.NVN / 'nvn_vk.c')
        body = next(m[0] for m in check_spec.DEF.finditer(ir) if m[1] == 'nvn_flag_slow')
        self.assertNotIn('@ab_init(', body)
        self.assertNotIn('store atomic', body)
        self.assertIn('@pthread_mutex_lock(', body)
        before, critical = body.split('@pthread_mutex_lock(')
        critical, after = critical.split('@pthread_mutex_unlock(')
        self.assertIn('@flag_mu', critical.splitlines()[0])
        self.assertIn('@flag_mu', after.splitlines()[0])
        self.assertIn('@ab_names(', critical)
        self.assertIn('ptr @ab,', critical)
        self.assertNotIn('ptr @ab,', before + after)

    def test_owner_paths(self):
        ir = check_spec.compile_ir(check_spec.NVN / 'nvn_draw.c')
        functions = {name: (calls, writes) for name, calls, writes, _ in check_spec.scan(check_spec.NVN / 'nvn_draw.c', ir)}
        calls, writes = functions['draw_record_one']
        self.assertNotIn('nvn_xfb_read_count', calls)
        self.assertNotIn('nvn_depth_snapshot', calls)
        self.assertFalse([item for item in writes if item[0] == 'indirect'])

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
