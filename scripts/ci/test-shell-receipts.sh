set -euo pipefail
s=$(mktemp -d "${TMPDIR:-/tmp}/sg.XXXXXX")
trap 'rm -rf -- "$s"' EXIT
trap 'exit 124' TERM
export TMPDIR=$s CI_WORK=$s/work RELIFT_CI=1
python3 - "$s" <<'PY'
from pathlib import Path
import os
import statistics
import subprocess
import sys
import time

scratch = Path(sys.argv[1])
fixture = 'scripts/ci/test-receipt-fixtures/shell_fixture.sh'
suite = 'scripts/ci/zero-tests-log-test.sh'
reader = [sys.executable, '-B', 'scripts/ci/test-receipts.py']

def check(root, allow=False):
    cmd = reader + [str(root)]
    if allow:
        path = root / 'optional.tsv'
        path.write_text('shell_fixture\toptional_case\n', encoding='utf-8')
        cmd.extend(('--optional', str(path)))
    return subprocess.run(cmd, text=True, capture_output=True)

def test(label, **overrides):
    root = scratch / label
    root.mkdir()
    env = dict(os.environ, RELIFT_TEST_RECEIPTS_DIR=str(root), **overrides)
    result = subprocess.run(['bash', fixture], env=env, text=True, capture_output=True)
    return root, env, result

root, env, run = test('optional', FIXTURE_OMIT='1')
assert run.returncode == 0 and 'optional_case: optional shell prerequisite unavailable' in run.stderr, run
bad = check(root)
assert bad.returncode == 1 and 'optional_case: skip is not optional' in bad.stderr, bad
ok = check(root, allow=True)
assert ok.returncode == 0 and '2 ran, 1 skipped' in ok.stdout, ok
subprocess.run(['bash', fixture], env=env, capture_output=True, check=True)
assert len(list(root.glob('*.plan'))) == 2 and len(list(root.glob('*.result'))) == 2
root, _, run = test('early', FIXTURE_EXIT='1')
assert run.returncode == 0, run
bad = check(root)
assert bad.returncode == 1 and 'optional_case: planned, no result' in bad.stderr, bad
root, _, run = test('failed', FIXTURE_FAIL='1')
assert run.returncode == 1, run
bad = check(root)
assert bad.returncode == 1 and 'required_case: fail' in bad.stderr, bad
root, _, run = test('blank', FIXTURE_OMIT='1', FIXTURE_EMPTY_REASON='1')
assert run.returncode == 1 and 'optional_case: skip needs a reason' in run.stderr, run
assert check(root).returncode == 1
print('SHELL_RECEIPT_CONTROLS rc=0', flush=True)

series = {False: [], True: []}
for i, on in enumerate((False, True, True, False) * 4):
    root = scratch / f'bench-{i}'
    root.mkdir()
    env = os.environ.copy()
    if on:
        env['RELIFT_TEST_RECEIPTS_DIR'] = str(root)
    start = time.monotonic()
    run = subprocess.run(['bash', suite], env=env, text=True, capture_output=True, check=True)
    series[on].append(time.monotonic() - start)
    assert run.stdout == 'zero-tests-log-test: ok\n', run
    if on:
        result = check(root)
        assert result.returncode == 0 and '3 ran, 0 skipped' in result.stdout, result
    else:
        assert not list(root.iterdir())
for on, values in series.items():
    print(f'SHELL_TIMING on={on} median={statistics.median(values):.6f}s samples={values}', flush=True)
print(f'SHELL_TIMING extra={statistics.median(series[True]) - statistics.median(series[False]):+.6f}s', flush=True)
PY
