"""Regenerate log.in from little-endian V_LOG_F32 results for 0x3f000000..0x3fffffff.

The fitted cubic coefficients below use a Q30 main result, splitting interval 1
in half. Two sets of ten bands handle cancellation near one. For each segment,
fix the slope on its integer grid and fit the remaining terms to the intervals
between captured results and the next representable value. The residuals are
one unit of Q30 in the main path or one output ULP on the inner path.

Full-domain digest, as defined in exp.py, both waves and chips, MODE 0xc0,
IEEE off: e89c7b9f9d8deebe631ed7cb5110ef2a508cfe95be27a2aefff4a8322df206ab.
"""

import hashlib
import sys

import numpy as np

from probes import emit


N = 1 << 23
M = 1 << 18
COEFFICIENTS = np.array([
    [15, 12102179, -387045500, 7703389],
    [47667825, 11735468, -364106764, 7195708],
    [93912517, 11390291, -342871658, 6440035],
    [138816594, 11064855, -323568175, 5910108],
    [182455591, 10757500, -305849649, 5437276],
    [224898847, 10466758, -289548044, 5014132],
    [266210154, 10191316, -274515480, 4633609],
    [306448312, 9930003, -260623742, 4290609],
    [345667679, 9681753, -247759949, 3980313],
    [383918558, 9445614, -235826082, 3699833],
    [421247645, 9220718, -224733738, 3444815],
    [457698312, 9006284, -214405535, 3212333],
    [493310964, 8801596, -204773212, 3000204],
    [528123258, 8606005, -195776164, 2806971],
    [562170399, 8418918, -187358509, 2629202],
    [595485263, 8239793, -179472968, 2466815],
    [628098719, 8068131, -172074852, 2317452],
    [660039693, 7903475, -165124746, 2179777],
    [691335339, 7745406, -158587945, 2053398],
    [722011229, 7593536, -152431199, 1936097],
    [752091435, 7447506, -146625829, 1827269],
    [781598650, 7306987, -141145782, 1726344],
    [810554297, 7171673, -135967426, 1632834],
    [838978616, 7041279, -131069921, 1546987],
    [866890752, 6915542, -126431562, 1466329],
    [894308853, 6794217, -122034441, 1390498],
    [921250083, 6677075, -117862986, 1321537],
    [947730761, 6563905, -113903019, 1255391],
    [973766367, 6454506, -110138184, 1193827],
    [999371610, 6348694, -106557002, 1137541],
    [1024560488, 6246298, -103151372, 1083516],
    [1049346329, 6147160, -99900549, 1032896],
    [47667912, 11735350, -363639742, 6879951],
    [53, 24204406, -3024820, -598],
    [96, 24204406, -6051285, 754],
    [550, 24204406, -12102108, 2003],
    [440, 24204406, -24205118, 8634],
    [93, 24204406, -48408149, 31056],
    [78, 24204406, -96816742, 124921],
    [254, 24204406, -193633502, 499771],
    [117, 24204406, -387266937, 1999004],
    [24646, 24204372, -774247306, 7795585],
    [182828, 24204144, -1546791758, 30135636],
    [376, 24204406, 1510136, 2448],
    [19, 24204406, 3025389, 198],
    [-269, 24204406, 6051544, 117],
    [-138, 24204406, 12102342, 1670],
    [-114, 24204406, 24204298, 7685],
    [-10, 24204406, 48407912, 31791],
    [-7, 24204406, 96815865, 127174],
    [-1, 24204406, 193631661, 508807],
    [4, 24204406, 387263288, 2035269],
    [-25597, 24204442, 774228620, 8353729],
], dtype=np.int64)


def pack(value, scale):
    """Round a signed fixed-point value down to binary32."""
    sign = value < 0
    mag = np.abs(value)
    top = np.frexp(mag)[1].astype(np.int64) - 1
    right = np.maximum(top - 23, 0)
    left = np.maximum(23 - top, 0)
    mantissa = ((mag + ((1 << right) - 1) * sign) >> right) << left
    bits = (sign.astype(np.int64) << 31) + ((126 + top - scale) << 23) + mantissa
    return np.where(mag == 0, 0, bits)


def main_corrections(rows, segment):
    x = np.arange(M)
    index = x + segment * M
    a, b, c, d = COEFFICIENTS[np.where((segment == 1) & (x >= M // 2), 32, segment)].T
    square = x * x >> 12
    q = a + (x * b >> 16) + ((square * (c + (d * x >> 18))) >> 33)
    above = ((index >= M) & (index < 3474675)) | (index >= N - M)
    target = rows[above.astype(int), index]
    q -= (~above).astype(np.int64) << 30
    changed = pack(q, 30) != target
    up = pack(q[changed] + 1, 30) == target[changed]
    if np.any(pack(q[changed] + np.where(up, 1, -1), 30) != target[changed]):
        raise ValueError('bad main fit')
    return ((index[changed] << 1) | up).tolist()


def inner_corrections(rows, below):
    x = np.arange(64, M)
    g = np.maximum(8, np.frexp(x)[1].astype(np.int64) - 1)
    a, b, c, d = COEFFICIENTS[33 + 10 * below + g - 8].T
    top = np.where(g >= 14, 17, np.where(g >= 10, 13, 9))
    square = (x * x << 4) >> (2 * (top - 9))
    linear = (x * b >> (top - 3)) << (8 + top - g)
    width = 24 - 2 * (top - g)
    q = a + linear + ((square * (c + (d * x >> (g + 1)))) >> width)
    bits = pack(-q, 58 - g + below) ^ (0 if below else 0x80000000)
    diff = rows[1 - below, -x if below else x] - bits
    if np.max(np.abs(diff)) > 1:
        raise ValueError('bad inner fit')
    changed = diff != 0
    keys = N + below * M + x[changed]
    return ((keys << 1) | (diff[changed] > 0)).tolist()


def generate(path):
    rows = np.memmap(path, '<u4', 'r').reshape(2, N)
    if hashlib.sha256(rows).hexdigest() != '89e5e4db2041ecf5a0af763d022df06dc6b6a446d59bf81f6e481f7529606896':
        raise ValueError('unexpected capture')
    coefficients = COEFFICIENTS.astype(np.uint32).ravel().tolist()
    tiny = rows[1, :64].tolist() + [0] + rows[0, :-64:-1].tolist()
    corrections = []
    for j in range(32):
        corrections.extend(main_corrections(rows, j))
    for below in range(2):
        corrections.extend(inner_corrections(rows, below))
    emit(coefficients + tiny, corrections, 3456)


if __name__ == '__main__':
    generate(sys.argv[1])
