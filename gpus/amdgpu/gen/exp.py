"""Regenerate exp.in from V_EXP_F32 e32 wave32 or wave64, MODE 0xc0, IEEE off.

Each row holds the full ascending mantissa sweep for one sign/exponent as
little-endian u32 differences (first word unchanged, then current - previous).
Rows: positive biased exponents 103..127 inclusive, then the same negative.
Higher finite unsaturated inputs reuse these fractions; smaller inputs give 1.
The SHA-256 of the concatenated 512 binary SHA-256 digests of the full output
rows (absolute words, ascending input bits) on both gfx1036 and gfx1150 is
5c21abd9b57a805e3bf983bdb831bc0ca2a70b6f44ae9a3c968d953d568666f7.
"""

import hashlib
import sys

import numpy as np

from probes import emit


N = 1 << 23


def quadratic(x, y, a, b, c, d):
    """Find the first upper threshold at minimum classification error."""
    linear = b * x
    step = np.floor(linear * 32 + np.where(linear >= 262144, 0.5, 0.25))
    residual = y - a - step / 32 - 0.5
    square = np.floor(x * x * 2**24) / 2**24
    distance = residual - square * (c + d * x)
    close = (np.abs(np.abs(distance + 0.5) - 0.5) < 0.06) & (x > 0.001)
    below = distance[close] < -0.25
    thresholds = (distance[close] + below) / square[close] + c
    order = thresholds.argsort()
    loss = np.r_[0, (2 * below[order].astype(int) - 1).cumsum()]
    return thresholds[order[loss.argmin()]]


def fit(row):
    """Fit each cubic to 2^[1,2), then snap the intercept, cubic and slope."""
    y = row.reshape(32, -1).astype(float) - (127 << 23)
    x = np.arange(1 << 18) / 2**18
    basis = np.stack([x**i for i in range(4)])
    initial = y @ np.linalg.pinv(basis)
    a = np.rint(initial[:, 0] * 32) / 32
    d = np.rint(initial[:, 3] * 2) / 2
    residual = y - a[:, None] + 1 / 128 - d[:, None] * x**3
    b, c = (residual @ np.linalg.pinv(basis[1:3])).T
    b = np.rint(b * 32) / 32
    c = np.array([quadratic(x, *args) for args in zip(y, a, b, c, d, strict=True)])
    return np.rint(np.stack([a * 32, b * 32, c * 2**19, d * 2])).astype(np.int64)


def generate(path):
    rows = np.memmap(path, '<u4', 'r').reshape(50, N)
    if hashlib.sha256(rows).hexdigest() != '61ec029b0cf0b3c3540ebd005b27ed52caeae575e06e77d65be729e21384068a':
        raise ValueError('unexpected capture')
    table = fit(rows[24].cumsum(dtype=np.uint32))
    exceptions = set()
    for j, row in enumerate(rows):
        output = row.cumsum(dtype=np.uint32)
        for start in range(0, N, 1 << 18):
            index = np.arange(start, start + (1 << 18), dtype=np.int64)
            fixed = ((N + index) << (j % 25 + 6)) >> 24
            if j >= 25:
                fixed = ~fixed
            fraction = fixed & 0x1fffffff
            a, b, c, d = table[:, fraction >> 24]
            x = fraction & 0xffffff
            z = x >> 6
            linear = b * x
            step = (linear + np.where(linear < 1 << 47, 1 << 22, 1 << 23)) >> 24
            curve = ((z * z) >> 12) * (c + d * z) >> 38
            bits = ((126 + (fixed >> 29)) << 23) + ((a + step + curve + 16) >> 5)
            diff = output[index] - bits
            if np.max(np.abs(diff)) > 1:
                raise ValueError('bad fit')
            changed = diff != 0
            exceptions.update((((fraction[changed] >> 5) << 1) | (diff[changed] > 0)).tolist())
    emit(table.T.ravel().tolist(), exceptions, 4096)


if __name__ == '__main__':
    generate(sys.argv[1])
