import unittest

from window_samples import collect


class WindowSamples(unittest.TestCase):
    def test_only_selected_threads_in_half_open_windows(self):
        rows = [
            f" {tid}  1.{ns:09}: 500013 cycles/u: 7f guest::main_app::fn_00000012 (game)"
            for tid in (21, 23)
            for ns in (9, 10, 13, 14, 17, 18)
        ]
        rows.append("21 1.000000013: 413 instructions:u: a1 rl_load32 (game)")
        rows.append("21 1.000000017: 420 cycles:u: b2 __futex_wait (libc.so.6)")
        windows = [(1000000010, 1000000014), (1000000017, 1000000018)]
        result = collect(rows, {21: 11}, windows)
        self.assertEqual(result, {
            (11, "cycles", "guest::main_app::fn_00000012", "game"): 1500039,
            (11, "instructions", "rl_load32", "game"): 413,
            (11, "cycles", "__futex_wait", "libc.so.6"): 420,
        })
