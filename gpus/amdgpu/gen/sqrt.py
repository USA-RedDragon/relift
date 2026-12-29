"""Pack the gfx1036 wave64 c0 square root capture, with signed unit corrections."""

import hashlib
import sys
from pathlib import Path

import numpy as np
from cubic import emit


def generate(capture):
    raw = capture.read_bytes()
    if hashlib.sha256(raw).hexdigest() != '0d8cdd60f45686736fd28b093196d1548abf50962a29593f2667debef0fe4b63':
        raise ValueError('unexpected native capture')
    fit = Path(__file__).with_name('sqrt-fit.tsv').read_text().splitlines()
    data = np.frombuffer(raw, dtype='<u4', count=1 << 24).reshape(32, -1)
    x = np.arange(1 << 19, dtype=np.int64)
    z = x >> 2
    square = (z * z) >> 11
    coeff, corrections = [], []
    for i, (target, line) in enumerate(zip(data, fit, strict=True)):
        a, b, c, d, count = map(int, line.split())
        linear = b * x
        step = (linear + np.where(linear > 1 << 42, 1 << 18, 1 << 17)) >> 19
        curve = (square * ((c << 17) - d * z)) >> 40
        approx = 0x40000000 - ((a - step + curve + 16) >> 5)
        error = target.astype(np.int64) - approx
        changed = np.flatnonzero(error)
        if len(changed) != count or np.max(np.abs(error)) > 1:
            raise ValueError(f'bad segment {i}')
        coeff.extend((a, b, c, d))
        corrections.extend(((((i << 19) + changed) << 1) | (error[changed] > 0)).tolist())
    emit(coeff, corrections, 512)


if __name__ == '__main__':
    generate(Path(sys.argv[1]))
