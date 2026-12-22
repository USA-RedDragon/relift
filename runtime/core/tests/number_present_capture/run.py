import os
from pathlib import Path
import subprocess
import tempfile

core = Path(__file__).resolve().parents[2]
tmp = os.environ.get('TMPDIR')
with tempfile.TemporaryDirectory(prefix='present-parser-', dir=tmp) as work:
    env = dict(os.environ, TMPDIR=work)
    exe = str(Path(work) / 'entry')
    subprocess.run(['cc', '-D_GNU_SOURCE', '-std=c11', '-ffunction-sections', '-fdata-sections',
                    '-I', str(core), '-I', str(core / 'include'), str(Path(__file__).with_name('entry.c')),
                    str(Path(__file__).with_name('unreachable.c')), '-Wl,--gc-sections', '-no-pie', '-pthread',
                    '-lm', '-o', exe],
                   check=True, env=env)
    subprocess.run([exe, 'family:3', ':family', '3', '0', '0'], check=True, env=env)
    subprocess.run([exe, 'family:5-8', ':family', '1', '5', '8'], check=True, env=env)
    subprocess.run([exe, '3/child', ':3/child', '1', '0', '0'], check=True, env=env)
    extra_valid = [
        ('family', ':family', '1', '0', '0'),
        ('family:notes:3', ':family:notes', '3', '0', '0'),
        ('family:3:5-8', ':family', '3', '5', '8'),
        ('3:4', ':3', '4', '0', '0'),
        ('family:notes:5-8', ':family:notes', '1', '5', '8'),
        ('3/child:4', ':3/child', '4', '0', '0'),
    ]
    for value, folder, every, start, end in extra_valid:
        subprocess.run([exe, value, folder, every, start, end], check=True, env=env)
    windows = [
        ('C:\\capture-dir', 'C:\\capture-dir', '1', '0', '0'),
        ('C:\\capture-dir:3', 'C:\\capture-dir', '3', '0', '0'),
        ('C:\\capture-dir:5-8', 'C:\\capture-dir', '1', '5', '8'),
        ('C:\\capture-dir:2:5-8', 'C:\\capture-dir', '2', '5', '8'),
    ]
    for value, folder, every, start, end in windows:
        subprocess.run([exe, value, folder, every, start, end, 'raw'], check=True, env=env)
    maximum = '18446744073709551615'
    invalid_every = ['-1', '+1', '0', '18446744073709551616', '1x', '', ' 1', '1 ']
    invalid_range = ['1-18446744073709551616', '18446744073709551616-18446744073709551615',
                     '1-2x', '1--2', '2-1', '1-1', '0-', '1-2-3', '1 -2']
    for value in invalid_every:
        expected = '1..' + maximum
        subprocess.run([exe, value, expected], check=True, env=env)
    for value in invalid_range:
        subprocess.run([exe, value, '0..' + maximum], check=True, env=env)
    valid = [('1', '1', '0', '0'), (maximum, maximum, '0', '0'),
             ('0-1', '1', '0', '1'), ('2:5-8', '2', '5', '8'),
             ('2:0-' + maximum, '2', '0', maximum),
             ('0' * 1100 + '1', '1', '0', '0'),
             ('1:' + '0' * 1100 + '5-8', '1', '5', '8')]
    for value, every, start, end in valid:
        subprocess.run([exe, value, '', every, start, end], check=True, env=env)
    print(f'PASS {3 + len(extra_valid) + len(windows) + len(invalid_every) + len(invalid_range) + len(valid)} present.capture entry cases')
