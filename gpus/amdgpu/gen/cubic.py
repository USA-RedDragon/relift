"""Index sorted (key, sign) pairs by their high bits, packing two suffixes per word."""


def pack(coefficients, corrections, buckets):
    keys = sorted(corrections)
    if len(keys) >= 65536 or len({k >> 1 for k in keys}) != len(keys):
        raise ValueError('oversized table or conflicting corrections')
    values = list(coefficients)
    end = 0
    for bucket in range(buckets):
        start = end
        while end < len(keys) and keys[end] >> 16 == bucket:
            end += 1
        if end - start > 256:
            raise ValueError('oversized bucket')
        values.append((start | ((end - 1) << 16)) if end > start else 0xffffffff)
    if end != len(keys):
        raise ValueError('key outside table')
    if len(keys) % 2:
        keys.append(0)
    values.extend((lo & 65535) | ((hi & 65535) << 16) for lo, hi in zip(keys[::2], keys[1::2], strict=True))
    return values


def emit(coefficients, corrections, buckets):
    values = pack(coefficients, corrections, buckets)
    print('[')
    for offset in range(0, len(values), 8):
        print('    ' + ', '.join(map(str, values[offset:offset + 8])) + ',')
    print(']')
