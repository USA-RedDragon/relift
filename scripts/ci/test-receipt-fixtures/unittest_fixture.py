import os
import unittest


class Fixture(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if os.getenv('FIXTURE_CLASS_OMIT'):
            raise unittest.SkipTest('authored class prerequisite unavailable')

    def test_completes(self):
        print('test invented_telemetry ... skipped: not a unittest outcome')

    @unittest.expectedFailure
    def test_expected_failure(self):
        self.fail('authored failure')

    def test_missing_optional_prerequisite(self):
        if os.getenv('FIXTURE_OMIT'):
            self.skipTest('authored prerequisite unavailable')

    def test_exits_early(self):
        if os.getenv('FIXTURE_EXIT'):
            os._exit(0)


if __name__ == '__main__':
    unittest.main()
