"""Place sparse signed corrections in three independently addressed two-way buckets."""

from collections import deque


def probes(key, buckets):
    """For fixed suffix and choice, adding a constant permutes the bucket numbers."""
    high, low = divmod(key, 4096)
    if not 0 <= high < buckets:
        raise ValueError('correction outside key domain')
    for choice, multiplier in enumerate((0x9e3779b1, 0x85ebca77, 0xc2b2ae3d)):
        mix = (low * multiplier & 0xffffffff) >> 20
        yield (high + mix) % buckets, low | choice << 12


def place(corrections, buckets):
    """Breadth-first augmenting paths: move displaced entries only once a slot is free."""
    slots = [None] * (2 * buckets)
    source = {}
    for entry in sorted(corrections):
        key, sign = divmod(entry, 2)
        if key in source:
            raise ValueError('duplicate correction')
        source[key] = sign
        queue = deque([key])
        parents = {key: None}
        while queue:
            current = queue.popleft()
            for bucket, tag in probes(current, buckets):
                for i in (2 * bucket, 2 * bucket + 1):
                    if slots[i] is None:
                        break
                    other, _ = slots[i]
                    if other not in parents:
                        parents[other] = current, i, tag
                        queue.append(other)
                else:
                    continue
                break
            else:
                continue
            while True:
                slots[i] = current, tag | source[current] << 15
                if current == key:
                    break
                current, i, tag = parents[current]
            break
        else:
            raise ValueError('no collision-free placement')
    tags = [slot[1] if slot else 0xffff for slot in slots]
    return [lo | hi << 16 for lo, hi in zip(tags[::2], tags[1::2], strict=True)]


def emit(coefficients, corrections, buckets):
    values = list(coefficients) + place(corrections, buckets)
    print('[')
    for offset in range(0, len(values), 8):
        print('    ' + ', '.join(map(str, values[offset:offset + 8])) + ',')
    print(']')
