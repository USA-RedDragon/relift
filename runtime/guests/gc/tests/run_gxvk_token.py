import os
from pathlib import Path
import subprocess
import sys
import tempfile


MODES = (
    '', '--settings-off', '--settings-gate', '--game-file', '--public-lookup',
    '--failure-queue-lookup', '--failure-interleave', '--failure-end-up',
    '--failure-end-draw', '--failure-submit', '--failure-wait', '--failure-idle-oom',
    '--failure-idle-lost', '--failure-idle-unconfirmed', '--failure-older-lost',
    '--failure-pair-lost', '--failure-cached-lost', '--failure-create-unconfirmed',
    '--failure-create-exit',
)
LOSS = ('--failure-older-lost', '--failure-pair-lost')
ALLOWED_UNSUPPORTED = {}
STOP = ['relift stop report 1', 'kind: gc-gx',
        'summary: Cannot resolve a deferred EFB copy into guest RAM']


def run(binary, fifo, mode):
    with tempfile.TemporaryDirectory(prefix='relift-gxvk-') as tmp:
        root = Path(tmp)
        env = {**os.environ, 'HOME': tmp, 'XDG_DATA_HOME': str(root / 'data'),
               'XDG_CONFIG_HOME': str(root / 'config'), 'XDG_CACHE_HOME': str(root / 'cache'),
               'RELIFT_REPORT_DIR': str(root / 'reports'), 'RELIFT_VIDEO': 'headless'}
        ram = root / 'mem1'
        if mode in LOSS:
            ram.touch()
            env['RELIFT_GXVK_TEST_RAM'] = str(ram)
        if mode == '--game-file':
            settings = root / 'data' / 'relift' / 'games' / 'gc-test' / 'settings.json'
            settings.parent.mkdir(parents=True)
            settings.write_text('{"gpu.gc_resident":true}\n', encoding='utf-8')
        cwd = root / 'cwd'
        cwd.mkdir(mode=0o555)
        try:
            child = subprocess.run([binary, fifo, *([mode] if mode else [])], cwd=cwd,
                                   env=env, capture_output=True, text=True, timeout=60)
        finally:
            cwd.chmod(0o755)
        expected = 70 if mode in LOSS else 0
        problems = []
        if child.returncode != expected:
            problems.append(f'expected exit {expected}, got {child.returncode}')
        if mode in LOSS:
            reports = list((root / 'reports').glob('relift-stop-*.txt'))
            if len(reports) != 1 or reports[0].read_text(encoding='utf-8').splitlines()[:3] != STOP:
                problems.append('missing or incorrect deferred EFB copy stop report')
            with ram.open('rb') as mem:
                mem.seek(0x1D0C0)
                if mem.read(32768) != b'\xff' * 32768:
                    problems.append('device-lost snapshot changed guest RAM')
        name = mode or 'texture matrix'
        if problems:
            raise SystemExit(f'gxvk token {name}: {"; ".join(problems)}\n{child.stdout}{child.stderr}')
        detail = '\n'.join(line for line in (child.stdout + '\n' + child.stderr).splitlines()
                           if line.startswith('unsupported:'))
        if detail:
            reason = ALLOWED_UNSUPPORTED.get(mode, '').strip()
            message = f'gxvk token {name}: UNSUPPORTED: {detail.removeprefix("unsupported:").strip()}'
            if reason:
                message += f' (allowed: {reason})'
            if os.environ.get('RELIFT_CI') == '1' and not reason:
                raise SystemExit(message)
            print(message, flush=True)
            return
        print(f'gxvk token {name}: PASS', flush=True)


if __name__ == '__main__':
    binary, fifo, *modes = sys.argv[1:]
    for mode in modes or MODES:
        run(binary, fifo, mode)
