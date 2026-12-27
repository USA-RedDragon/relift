"""Fit PS5 RCP against a little-endian RADV v_rcp_f32_e32 mantissa sweep.

Pass raw output for inputs 0x3f800000..0x3fffffff. Both gfx1036 and gfx1150
produce the digest below. The other sweep digests are for each sign separately,
all 256 exponents in ascending order, mantissas 0..2^23 step 256. The special
set is signed zero, least/greatest subnormal and least normal (positive then
negative for each), then 7e800000 7e800001 7effffff 7f000000 7f7fffff 7f800000
ff800000 7fc01234 7f800001 ff800001. Combined order: mantissa, +, -, special.

sha256 mantissas 14140c5b4403336b8ffd4cf60f0e3981787076e11e7d03857b172b641dcc9009
sha256 positive e9d25a52aa0cd350a23bd5885bf684254b6fc6994852fa7fda90359b9bd18e3f
sha256 negative 63b5e5ba079ae4ef017e50c75557dea463cb4cb0ae700c692e7aab3d8b3dc22a
sha256 special 1cd2f6612ca0604a33f1b039b58203fbff67093483e27c37a183a6f6172eba62
sha256 combined 6ff9c31841b53d5f03c13f6cf399baf02ba0fba246e2d006372e3a787d8e5cdc
"""

import hashlib
import sys
from pathlib import Path

import numpy as np


def fit(y):
    """Fit the quarter-unit coefficients after accounting for linear rounding."""
    x = np.arange(1 << 18) / (1 << 18)
    z = np.floor(x * (1 << 17)) / (1 << 17)
    basis = np.stack((np.ones_like(x), x, z * z, z**3), axis=1)
    a, b = np.rint(4 * (y @ np.linalg.pinv(basis).T)[:, :2]).astype(np.int64).T
    linear = b[:, None] * x * 8
    step = np.floor(linear + np.where(linear < -(1 << 23), 0.5, 0.25))
    rem = y - a[:, None] / 4 - step / 32
    c, d = np.rint(4 * (rem @ np.linalg.pinv(basis[:, 2:]).T)).astype(np.int64).T
    return np.stack((a, -b, c, -d), axis=1)


def generate(path):
    bits = path.read_bytes()
    if hashlib.sha256(bits).hexdigest() != "14140c5b4403336b8ffd4cf60f0e3981787076e11e7d03857b172b641dcc9009":
        raise ValueError("unexpected mantissa sweep")
    y = np.frombuffer(bits, dtype="<u4").astype(np.int64).reshape(32, -1) - (125 << 23)
    coefficients = fit(y)
    exceptions = []
    x = np.arange(1 << 18, dtype=np.int64)
    z = x >> 1
    for i, (a, b, c, d) in enumerate(coefficients):
        linear = b * x
        step = (linear + np.where(linear > 1 << 38, 16383, 24575)) >> 15
        curve = ((z * z) >> 10) * ((c << 17) - d * z)
        rounded = ((curve - (1 << 31)) >> 38) + (a << 3) - step + 16
        diff = y[i] - (rounded >> 5)
        if np.max(np.abs(diff)) > 1:
            raise ValueError("bad fit")
        for j in np.flatnonzero(diff):
            exceptions.append(((i << 18 | int(j)) << 1) | int(diff[j] > 0))
    values = coefficients.ravel().tolist() + exceptions
    print("[")
    for offset in range(0, len(values), 8):
        print("    " + "".join(f"{v}, " for v in values[offset:offset + 8]).rstrip())
    print("]")


if __name__ == "__main__":
    generate(Path(sys.argv[1]))
