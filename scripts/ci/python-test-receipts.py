import os
from pathlib import Path
import runpy
import sys
import unittest

from receipt_io import Receipt


def test_names(test):
    if isinstance(test, unittest.TestSuite):
        for child in test:
            yield from test_names(child)
    else:
        yield test.id()


class ReceiptResult(unittest.TextTestResult):
    planned = ()

    def __init__(self, *args, **kwargs):
        super().__init__(*args, **kwargs)
        self.outcomes = {}
        self.unexpected = []

    def outcome(self, test, status):
        name = test.id()
        if name in self.planned:
            self.outcomes[name] = status
            return
        kind, _, scope = name.partition(' (')
        if scope.endswith(')') and kind in {'setUpClass', 'tearDownClass', 'setUpModule', 'tearDownModule'}:
            prefix = scope[:-1] + '.'
            matched = [case for case in self.planned if case.startswith(prefix)]
            if matched:
                for case in matched:
                    self.outcomes[case] = status
                return
        parent = getattr(test, 'test_case', None)
        if parent is not None and parent.id() in self.planned:
            name = parent.id()
            if self.outcomes.get(name) not in {'fail', 'error'}:
                self.outcomes[name] = status
            return
        self.unexpected.append(name)

    def addSuccess(self, test):
        super().addSuccess(test)
        self.outcomes.setdefault(test.id(), 'pass')

    def addExpectedFailure(self, test, err):
        super().addExpectedFailure(test, err)
        self.outcome(test, 'pass')

    def addUnexpectedSuccess(self, test):
        super().addUnexpectedSuccess(test)
        self.outcome(test, 'fail')

    def addError(self, test, err):
        super().addError(test, err)
        self.outcome(test, 'error')

    def addFailure(self, test, err):
        super().addFailure(test, err)
        self.outcome(test, 'fail')

    def addSkip(self, test, reason):
        super().addSkip(test, reason)
        self.outcome(test, 'skip' if reason.strip() else 'error')

    def addSubTest(self, test, subtest, err):
        super().addSubTest(test, subtest, err)
        if err is not None:
            self.outcome(test, 'fail')


def run_with_receipts(root, argv):
    module = argv[:2] == ['-m', 'unittest']
    suite = 'unittest' if module else Path(argv[0]).stem
    original = unittest.TextTestRunner.run
    observed = []

    def run(runner, test):
        names = list(test_names(test))
        receipt = Receipt(root, suite, names)
        if not names or len(names) != len(set(names)):
            raise ValueError(f'{suite}: empty or duplicate test inventory')
        if runner.resultclass is not unittest.TextTestResult:
            raise ValueError(f'{suite}: unsupported custom unittest result class')
        runner.resultclass = type('InvocationResult', (ReceiptResult,), {'planned': frozenset(names)})
        try:
            result = original(runner, test)
        finally:
            runner.resultclass = unittest.TextTestResult
        receipt.finish(result.outcomes.items())
        if result.unexpected or result.outcomes.keys() != set(names):
            raise ValueError(f'{suite}: incomplete or inconsistent unittest outcomes')
        observed.append(result.wasSuccessful())
        return result

    unittest.TextTestRunner.run = run
    try:
        try:
            if module:
                sys.argv = ['unittest', *argv[2:]]
                runpy.run_module('unittest', run_name='__main__', alter_sys=True)
            else:
                sys.argv = argv
                sys.path[0] = str(Path(argv[0]).resolve().parent)
                runpy.run_path(argv[0], run_name='__main__')
        except SystemExit as exc:
            if exc.code:
                raise
        if not observed or not all(observed):
            raise ValueError(f'{suite}: no successful unittest invocation reported')
    finally:
        unittest.TextTestRunner.run = original
    return 0


def main():
    argv = sys.argv[1:]
    if not argv or (argv[0].startswith('-') and argv[:2] != ['-m', 'unittest']):
        print('usage: python-test-receipts.py SCRIPT [args] | -m unittest [args]', file=sys.stderr)
        return 2
    root = os.environ.get('RELIFT_TEST_RECEIPTS_DIR')
    try:
        if not root:
            flags = (['-B'] if sys.flags.dont_write_bytecode else []) + (['-I'] if sys.flags.isolated else [])
            os.execv(sys.executable, [sys.executable, *flags, *argv])
        return run_with_receipts(Path(root).resolve(strict=True), argv)
    except (OSError, ValueError) as exc:
        print(f'python test receipts: {exc}', file=sys.stderr)
        return 1


if __name__ == '__main__':
    sys.exit(main())
