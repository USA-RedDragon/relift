set -euo pipefail
s=$(mktemp -d "${TMPDIR:-/tmp}/pg.XXXXXX")
trap 'rm -rf -- "$s"' EXIT
trap 'exit 124' TERM
export TMPDIR=$s RELIFT_CI=1
python3 - "$s" <<'PY'
from pathlib import Path
import os
import statistics
import subprocess
import sys
import time

scratch = Path(sys.argv[1])
reader = [sys.executable, '-B', 'scripts/ci/test-receipts.py']
launcher = [sys.executable, '-B', 'scripts/ci/python-test-receipts.py']
fixture = 'scripts/ci/test-receipt-fixtures/unittest_fixture.py'

def invocation(label, *args, **overrides):
    root = scratch / label
    root.mkdir()
    env = dict(os.environ, RELIFT_TEST_RECEIPTS_DIR=str(root), **overrides)
    run = subprocess.run(launcher + list(args), env=env, text=True, capture_output=True)
    return root, env, run

def check(root, optional=None):
    cmd = reader + [str(root)]
    if optional:
        path = root / 'optional.tsv'
        path.write_text(optional, encoding='utf-8')
        cmd += ['--optional', str(path)]
    return subprocess.run(cmd, text=True, capture_output=True)

root, env, run = invocation('mixed', fixture, '-b', FIXTURE_OMIT='1')
assert run.returncode == 0, run
bad = check(root)
case = '__main__.Fixture.test_missing_optional_prerequisite'
assert bad.returncode == 1 and f'{case}: skip is not optional' in bad.stderr, bad
ok = check(root, f'unittest_fixture\t{case}\n')
assert ok.returncode == 0 and '3 ran, 1 skipped' in ok.stdout, ok
subprocess.run(launcher + [fixture, 'Fixture.test_completes'], env=env, capture_output=True, check=True)
assert len(list(root.glob('*.plan'))) == 2
root, _, run = invocation('early', fixture, FIXTURE_EXIT='1')
assert run.returncode == 0, run
bad = check(root)
assert bad.returncode == 1 and 'Fixture.test_exits_early: missing result receipt' in bad.stderr, bad
root, _, run = invocation('class-skip', fixture, FIXTURE_CLASS_OMIT='1')
assert run.returncode == 0, run
bad = check(root)
assert bad.returncode == 1 and 'Fixture.test_completes: skip is not optional' in bad.stderr, bad
assert '0 ran, 4 skipped' in bad.stdout, bad
root, _, run = invocation('none', fixture, '-k', 'nonexistent')
assert run.returncode == 1 and check(root).returncode == 1, run
root, _, run = invocation('discover', '-m', 'unittest', 'discover', '-s', 'scripts/ci/test-receipt-fixtures',
                          '-p', 'unittest_fixture.py')
assert run.returncode == 0 and check(root).returncode == 0, run
print('PYTHON_RECEIPT_CONTROLS rc=0', flush=True)

suite = 'scripts/ci/test_test_receipts.py'
series = {False: [], True: []}
for i, on in enumerate((False, True, True, False) * 4):
    root = scratch / f'bench-{i}'
    root.mkdir()
    env = os.environ.copy()
    if on:
        env['RELIFT_TEST_RECEIPTS_DIR'] = str(root)
    cmd = launcher + [suite] if on else [sys.executable, '-B', suite]
    start = time.monotonic()
    run = subprocess.run(cmd, env=env, text=True, capture_output=True, check=True)
    series[on].append(time.monotonic() - start)
    assert 'Ran 10 tests' in run.stderr, run
    if on:
        result = check(root)
        assert result.returncode == 0 and '10 ran, 0 skipped' in result.stdout, result
for on, values in series.items():
    print(f'PYTHON_TIMING on={on} median={statistics.median(values):.6f}s samples={values}', flush=True)
print(f'PYTHON_TIMING extra={statistics.median(series[True]) - statistics.median(series[False]):+.6f}s', flush=True)
PY
