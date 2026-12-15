"""Negative controls for the headless wasm frame comparison."""
import unittest

import frames


class Comparison(unittest.TestCase):
    def test_native_uses_submit_not_present_intervals(self):
        rows = ['PAN 21 10000000 11000000 0', 'PAN 41 28000000 31000000 0']
        self.assertEqual(frames.native(rows), [1, 3])
        for bad in ['PAN 41 0 31000000 0', 'PAN 41 300 200 0', 'PAN 41 300 400 1']:
            with self.assertRaises(ValueError):
                frames.native([bad])

    def test_browser_uses_complete_nonoverlapping_maps(self):
        data = dict(rows=[[1, 2], [10, 13]], err=[], overlap=0, pipelines=0)
        self.assertEqual(frames.browser(data), [1, 3])
        for bad in [dict(rows=[]), dict(rows=[[1, 3], [2, 5]]), dict(err=['map']),
                    dict(pipelines=1), dict(overlap=1), dict(rows=[[1, float('nan')]])]:
            with self.assertRaises(ValueError):
                frames.browser(data | bad)


if __name__ == '__main__':
    unittest.main()
