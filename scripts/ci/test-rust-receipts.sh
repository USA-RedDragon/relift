set -euo pipefail
s=$(mktemp -d "${TMPDIR:-/tmp}/rg.XXXXXX")
trap 'rm -rf -- "$s"' EXIT
trap 'exit 124' TERM
export TMPDIR=$s RELIFT_CI=1 RUSTUP_AUTO_INSTALL=0 CARGO_NET_OFFLINE=true
rustc --test scripts/ci/test-receipt-fixtures/libtest.rs -o "$s/libtest"
python3 - "$s" <<'PY'
from pathlib import Path
import os
import subprocess
import sys

scratch = Path(sys.argv[1])
reader = ['python3', '-B', 'scripts/ci/test-receipts.py']
launcher = ['python3', '-B', 'scripts/ci/rust-test-receipts.py', str(scratch / 'libtest')]

def invoke(label, *args, omit=False, early=False):
    root = scratch / label
    root.mkdir()
    env = dict(os.environ, RELIFT_TEST_RECEIPTS_DIR=str(root))
    if omit:
        env['FIXTURE_OMIT'] = '1'
    if early:
        env['FIXTURE_EXIT'] = '1'
    run = subprocess.run(launcher + list(args), env=env, text=True, capture_output=True)
    return root, env, run

def check(path, optional=None):
    args = reader + [str(path)]
    if optional:
        allow = path / 'optional.tsv'
        allow.write_text(optional)
        args += ['--optional', str(allow)]
    return subprocess.run(args, text=True, capture_output=True)

root, env, run = invoke('mixed', omit=True)
assert run.returncode == 0, run
bad = check(root)
assert bad.returncode == 1 and 'soft_prerequisite: skip is not optional' in bad.stderr, bad
assert 'ignored_prerequisite: skip is not optional' in bad.stderr, bad
assert 'captured_prerequisite: skip is not optional' in bad.stderr, bad
ok = check(root, 'libtest\tsoft_prerequisite\nlibtest\tignored_prerequisite\nlibtest\tcaptured_prerequisite\n')
assert ok.returncode == 0 and '4 ran, 3 skipped' in ok.stdout, ok
assert any('expected_panic\tpass\n' in p.read_text() for p in root.glob('*.result'))
subprocess.run(launcher + ['completes', '--exact'], env=env, check=True, capture_output=True)
assert len(list(root.glob('*.plan'))) == 2
root, _, run = invoke('early', 'exits_early', '--exact', early=True)
assert run.returncode == 1, run
bad = check(root)
assert bad.returncode == 1 and 'exits_early: planned, no result' in bad.stderr, bad
root, _, run = invoke('none', 'nonexistent', '--exact')
assert run.returncode == 1 and check(root).returncode == 1, run
root, _, run = invoke('nocapture', '--nocapture')
assert run.returncode == 1 and 'libtest: receipts manage libtest capture; unsupported option --nocapture' in run.stderr, run
assert not list(root.glob('*.plan'))
print('RUST_RECEIPT_CONTROLS rc=0', flush=True)
PY
cargo test --offline --locked -p relift-proc --lib --no-run --message-format=json >"$s/proc.json"
python3 - "$s" <<'PY'
from pathlib import Path
import json
import os
import statistics
import subprocess
import sys
import time

scratch = Path(sys.argv[1])
exe, = [a['executable'] for line in (scratch / 'proc.json').read_text().splitlines()
        if (a := json.loads(line)).get('executable') and a['target']['name'] == 'relift_proc']
series = {False: [], True: []}
for i, on in enumerate((False, True, True, False) * 3):
    home = scratch / f'bench-{i}'
    home.mkdir()
    env = dict(os.environ)
    if on:
        env['RELIFT_TEST_RECEIPTS_DIR'] = str(home)
    start = time.monotonic()
    args = ['python3', '-B', 'scripts/ci/rust-test-receipts.py', exe] if on else [exe]
    r = subprocess.run(args, env=env, text=True, capture_output=True, check=True)
    series[on].append(time.monotonic() - start)
    assert 'test result: ok.' in r.stdout, r
    if on:
        assert len(list(home.glob('*.result'))) == 1
for on, values in series.items():
    print(f'RUST_TIMING on={on} median={statistics.median(values):.6f}s samples={values}', flush=True)
print(f'RUST_TIMING extra={statistics.median(series[True]) - statistics.median(series[False]):+.6f}s', flush=True)
PY
