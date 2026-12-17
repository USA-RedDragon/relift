#!/usr/bin/env python3
"""Plant real C mutations without editing the checkout or relying on stale IR."""
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

import check_publish as checker


class Publication(unittest.TestCase):
    def reject(self, mutation, diagnostic):
        nvn = checker.NVN
        unit = 'nvn_vk.c'
        original = (checker.NVN / unit).read_text()
        marker = 'static void par_publish(range_merge *m, vk_run *u)\n{'
        self.assertEqual(original.count(marker), 1)
        with TemporaryDirectory() as tmp:
            copy = Path(tmp) / unit
            copy.write_text(original.replace(marker, marker + '\n' + mutation))
            # Resolve other translation units (including ../../../core) as usual.
            with patch.object(checker, 'NVN') as base:
                base.__truediv__.side_effect = lambda name: copy if name == unit else nvn / name
                with self.assertRaisesRegex(ValueError, diagnostic):
                    checker.audit()

    def test_asm_comment(self):
        self.reject('__asm__ volatile("call probe_unknown # @strlen(" ::: "memory");', 'inline asm')

    def test_production_only(self):
        self.reject('#ifndef RL_CHECKS\nextern int probe_fail(void); (void)probe_fail();\n#endif',
                    'production.*probe_fail')

    def test_early_return(self):
        self.reject('if (m->trim) return;', 'par_publish:.*publication')


if __name__ == '__main__':
    unittest.main()
