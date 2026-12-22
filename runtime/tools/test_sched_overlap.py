"""Synthetic overlap of host scheduling and guest run tokens."""

import unittest
from sched_overlap import measure


class Overlap(unittest.TestCase):
    def test_preemption_and_concurrent_workers(self):
        trace = [
            "G 1 0 0 a 0",
            "R 1 0 b 0 0",
            "G 4 0 1 b 0",
            "L 7 0 0 a 0",
            "L 9 0 1 b 0",
        ]
        switches = [
            "thread 20 [001] 0.000000001: PERF_RECORD_SWITCH IN",
            "thread 20 [001] 0.000000002: PERF_RECORD_SWITCH OUT preempt",
            "thread 20 [002] 0.000000003: PERF_RECORD_SWITCH IN",
            "thread 21 [005] 0.000000004: PERF_RECORD_SWITCH IN",
        ]
        rows = list(
            measure(trace, switches, {20: 10, 21: 11}, [(1, 11, 10), (11, 13, 11)])
        )
        self.assertEqual(rows[0], (1, 11, 10, 7, 10, 3, 1, 5, 0, 1))
        self.assertEqual(rows[1], (11, 13, 11, 0, 0, 0, 0, 0, 0, 0))

    def test_reject_overlapping_windows(self):
        with self.assertRaises(ValueError):
            list(measure([], [], {10: 1}, [(1, 4, 1), (3, 5, 1)]))


if __name__ == "__main__":
    unittest.main()
