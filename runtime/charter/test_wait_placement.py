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

    def test_register_file_rule_rejects_real_core_access(self):
        matches = check.hits('core/bad.c', 'int f(void *c) { return c->x[0]; }', check.DENYLIST)
        self.assertIn(('register-file', 1, '->x['), matches)


if __name__ == '__main__':
    unittest.main()
