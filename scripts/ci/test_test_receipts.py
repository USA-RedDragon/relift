import importlib.util
from pathlib import Path
import tempfile
import unittest

SPEC = importlib.util.spec_from_file_location("test_receipts", Path(__file__).with_name("test-receipts.py"))
assert SPEC and SPEC.loader
receipts = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(receipts)


class TestReceipts(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)

    def write(self, name, text):
        (self.root / name).write_bytes(text.encode("utf-8"))

    def assert_error(self, word):
        errors = receipts.summarize(self.root, set())[2]
        self.assertTrue(any(word in error for error in errors), errors)

    def test_planned_case_without_result(self):
        self.write("core_tests.1.plan", "tests_before_kill\ntests_after_kill\n")
        self.write("core_tests.1.result", "tests_before_kill\tpass\n")
        self.assert_error("tests_after_kill: planned, no result")

    def test_result_without_plan(self):
        self.write("core_tests.1.result", "unplanned_test\tpass\n")
        self.assert_error("unplanned_test: result without plan")

    def test_duplicate_name(self):
        self.write("core_tests.1.plan", "duplicate_test\n")
        self.write("core_tests.1.result", "duplicate_test\tpass\nduplicate_test\tpass\n")
        self.assert_error("duplicate_test: duplicate result")

    def test_zero_planned_tests(self):
        self.write("core_tests.1.plan", "")
        self.write("core_tests.1.result", "")
        self.assert_error("core_tests.1: plan contains zero tests")

    def test_missing_receipt(self):
        self.write("core_tests.1.plan", "missing_result_test\n")
        self.assert_error("missing_result_test: missing result receipt")

    def test_truncated_receipt(self):
        self.write("core_tests.1.plan", "truncated_test\n")
        self.write("core_tests.1.result", "truncated_test\tpa")
        self.assert_error("truncated_test: truncated result receipt")

    def test_windows_line_endings(self):
        self.write("core_tests.1.plan", "windows_test\r\n")
        self.write("core_tests.1.result", "windows_test\tpass\r\n")
        self.assertEqual(receipts.summarize(self.root, set()), (1, [], []))

    def test_skip_not_optional(self):
        self.write("core_tests.1.plan", "mandatory_test\n")
        self.write("core_tests.1.result", "mandatory_test\tskip\n")
        self.assert_error("mandatory_test: skip is not optional")

    def test_optional_skip_does_not_count_as_ran(self):
        self.write("core_tests.1.plan", "optional_test\n")
        self.write("core_tests.1.result", "optional_test\tskip\n")
        ran, skipped, errors = receipts.summarize(self.root, {("core_tests", "optional_test")})
        self.assertEqual(ran, 0)
        self.assertEqual(skipped, [("core_tests.1", "optional_test")])
        self.assertIn("no tests ran", errors)

    def test_duplicate_suite_with_separate_invocations(self):
        self.write("core_tests.1-0.plan", "device_a_test\n")
        self.write("core_tests.1-0.result", "device_a_test\tpass\n")
        self.write("core_tests.1-1.plan", "device_b_test\n")
        self.write("core_tests.1-1.result", "device_b_test\tskip\n")
        self.assertEqual(
            receipts.summarize(self.root, {("core_tests", "device_b_test")}),
            (1, [("core_tests.1-1", "device_b_test")], []),
        )


if __name__ == "__main__":
    unittest.main()
