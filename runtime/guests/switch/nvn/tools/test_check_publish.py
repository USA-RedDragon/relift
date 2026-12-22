#!/usr/bin/env python3
"""Plant real C mutations without editing the checkout or relying on stale IR."""
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

import check_publish as checker


class Publication(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.binary = checker.build(tmp.name)

    def reject(self, mutation, diagnostic, marker='static void par_publish(range_merge *m, vk_run *u, uint32_t draws, int64_t h0, int64_t j0)\n{', prefix=''):
        unit = 'nvn_vk.c'
        original = (checker.NVN / unit).read_text()
        self.assertEqual(original.count(marker), 1)
        with TemporaryDirectory() as tmp:
            copy = Path(tmp) / unit
            copy.write_text(prefix + original.replace(marker, marker + '\n' + mutation))
            with self.assertRaisesRegex(ValueError, diagnostic):
                checker.audit(self.binary, copy)

    def test_image_publication_is_infallible(self):
        checker.audit(self.binary)
        self.reject('nvn_vk_written(e->image_write.image);', 'unreviewed call nvn_vk_written',
                    marker='static void publish_resident_write(const nvn_effect *e)\n{')

    def test_asm_comment(self):
        self.reject('__asm__ volatile("call probe_unknown # @strlen(" ::: "memory");', 'inline asm')

    def test_production_only(self):
        self.reject('#ifndef RL_CHECKS\nextern int probe_fail(void); (void)probe_fail();\n#endif',
                    'production.*probe_fail')

    def test_checks_only_internal(self):
        self.reject('#ifdef RL_CHECKS\nprobe_internal();\n#endif', 'checks:.*probe_internal',
                    prefix='static void probe_internal(void) {}\n')

    def test_accept_without_publication(self):
        self.reject('if (pos == 42) return PAR_ACCEPTED;', 'par_try:.*acceptance',
                    marker='static par_result par_try(vk_run *u, uint32_t pos)\n{')

    # The former join site is now the edge straight from successful preparation.
    accepted = '        par_why(refusal);\n        return PAR_REFUSED;\n    }'

    def test_helper_jump(self):
        self.reject('jump_if(pos);', 'par_try:.*successful preparation',
                    marker=self.accepted,
                    prefix='#include <setjmp.h>\nextern jmp_buf probe_buf;\n'
                           'static void jump_if(unsigned pos) { if (pos == 42) longjmp(probe_buf, 1); }\n')

    def test_self_contained_jump(self):
        self.reject('if (setjmp(jb)) return PAR_REFUSED; abort_join(pos);', 'par_try:.*successful preparation',
                    marker=self.accepted,
                    prefix='#include <setjmp.h>\nstatic jmp_buf jb;\n'
                           'static void abort_join(unsigned pos) { if (pos == 42) longjmp(jb, 1); }\n')

    def test_jump_after_accounting(self):
        self.reject('#ifdef RL_CHECKS\n(void)setjmp(jb);\n#endif', 'checks:.*setjmp',
                    marker='    par.draws_joined += draws;', prefix='#include <setjmp.h>\nstatic jmp_buf jb;\n')

    def test_early_return(self):
        self.reject('if (m->trim) return;', 'par_publish:.*publication')


if __name__ == '__main__':
    unittest.main()