import re
import sys
from pathlib import Path


def check(path):
    data = Path(path).read_bytes()
    if not data.endswith(b'\n'):
        raise ValueError('unfinished record')
    rows = iter(data.decode('ascii').split('\n'))
    header = next(rows)

    def expect(label):
        if next(rows, None) != label:
            raise ValueError(f'expected {label}')

    def block(width, prefix=''):
        row = next(rows, '')
        if not re.fullmatch(prefix + '[0-9a-f]' * (width * 2), row):
            raise ValueError('invalid bytes')
        return bytes.fromhex(row[len(prefix):])

    def call(name, must_pass=True):
        expect('begin ' + name)
        rc = int.from_bytes(block(4, 'rc-le '), 'little')
        if must_pass and rc:
            raise ValueError(f'{name} failed: {rc:08x}')
        return rc

    results = []
    if header == 'relift ps4 audio-ajm 1':
        for label in ('fe7007f0/8', 'fe7007f0/4', 'fe700590/8', 'fe700590/4'):
            expect(label)
            for name in ('init', 'register', 'create'):
                call(name)
            expect('begin control')
            expect('cursor 48')
            call('start')
            call('wait')
            job = block(8, 'job-le ')
            if job == b'\x67' * 8 or (label == 'fe7007f0/8' and any(job)):
                raise ValueError('missing result or failed baseline')
            if label == 'fe700590/8' and job != bytes.fromhex('040000806079feff'):
                raise ValueError('unexpected eight-byte ATRAC9 error control')
            results.append(f'{label} status={int.from_bytes(job[:4], "little"):08x} detail={int.from_bytes(job[4:], "little"):08x}')
            call('destroy')
            call('finalize')
    elif header == 'relift ps4 audio-state 1':
        call('init')
        if call('open', False) >= 1 << 31:
            raise ValueError('open failed')
        for phase in ('initial', 'output', 'drain', 'close'):
            if phase != 'initial':
                if phase == 'close':
                    call(phase)
                elif call(phase, False) != 512:
                    raise ValueError(f'{phase}: expected one 512-frame grain')
            for name in (('closed-stamp',) if phase == 'close' else ('port', 'system', 'stamp')):
                width = 8 if 'stamp' in name else 32
                for fill in (0x5a, 0xa5):
                    rc = call(name, phase != 'close')
                    raw = block(width)
                    mask = ''.join('.' if x == fill else 'x' for x in raw)
                    results.append(f'{phase} {name} fill={fill:02x} rc={rc:08x} changed={mask} bytes={raw.hex()}')
    else:
        raise ValueError('unknown group')
    expect('recorded')
    expect('')
    if next(rows, None) is not None:
        raise ValueError('trailing record')
    return results


if __name__ == '__main__':
    try:
        print('\n'.join(check(sys.argv[1])))
    except ValueError as error:
        sys.exit(str(error))
