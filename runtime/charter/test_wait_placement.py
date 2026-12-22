#!/usr/bin/env python3
"""The guest wait-tail probe belongs outside the guest-independent core."""
import pathlib
import unittest
import check


class WaitPlacementTest(unittest.TestCase):
    def test_guest_wait_probe_is_outside_core(self):
        runtime = pathlib.Path(check.RUNTIME)
        self.assertFalse((runtime / 'core/tests/test_vk_wait_hooks.py').exists())
        self.assertTrue((runtime / 'guests/switch/vk/tests/test_vk_wait_hooks.py').is_file())

    def test_c_hex_escape_is_not_a_register_word(self):
        source = r'''const char png[] = "\x00\x30\x90";
const char message[] = "x30";
const char escaped[] = "\\x30";
'''
        hits = check.hits('core/fixture.c', source, check.DENYLIST)
        self.assertEqual(hits, [('register-file', 2, 'x30'), ('register-file', 3, 'x30')])

    def test_register_file_rule_rejects_real_core_access(self):
        matches = check.hits('core/bad.c', 'int f(void *c) { return c->x[0]; }', check.DENYLIST)
        self.assertIn(('register-file', 1, '->x['), matches)


if __name__ == '__main__':
    unittest.main()
