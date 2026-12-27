import argparse
import hashlib
import itertools
import re
import sys


def validate(stream, test=False, result=lambda *_: None, evidence=lambda *_: None):
    digest = hashlib.sha256()
    raw_size = 0

    def lines():
        nonlocal raw_size
        for raw in stream:
            if not raw.endswith(b'\n'):
                raise ValueError('unterminated record')
            digest.update(raw)
            raw_size += len(raw)
            yield raw.strip().split()

    it = iter(lines())
    header = next(it)
    kind = b'CAPTURE-TEST-NOT-ZEN2-1' if test else b'CAPTURE-ZEN2-1'
    if len(header) != 8 or header[0] != kind:
        raise ValueError('wrong capture header')
    signature, family, model, stepping, xcr0, start, count = (int(s, 16) for s in header[1:])
    decoded_family = (signature >> 8) & 15
    decoded_model = (signature >> 4) & 15
    if decoded_family in (6, 15):
        decoded_model |= (signature >> 12) & 240
    if decoded_family == 15:
        decoded_family += (signature >> 20) & 255
    if (family, model, stepping) != (decoded_family, decoded_model, signature & 15) or xcr0 & 6 != 6:
        raise ValueError('CPUID fields or XCR0 disagree')
    if not test and (family, model) != (0x17, 0x71):
        raise ValueError('not the supported Zen 2 model')
    if (start, count) != (0, 1 << 32):
        raise ValueError('not the complete binary32 domain')
    names = b'rcpps rsqrtps rcpss rsqrtss vrcpps128 vrsqrtps128 vrcpss vrsqrtss vrcpps256 vrsqrtps256'.split()
    for f, name in enumerate(names):
        if next(it) != [b'FORM', f'{f:02x}'.encode(), name]:
            raise ValueError('form roster differs')
    for f, m, p in itertools.product(range(10), range(4), range(8)):
        row = next(it)
        if len(row) != 12 or row[0] != b'U' or [int(s, 16) for s in row[1:4]] != [f, m, p]:
            raise ValueError('missing, malformed or misordered upper-state row')
        if not all(re.fullmatch(rb'[0-9a-f]{8}', word) for word in row[4:]):
            raise ValueError('bad upper-state word')
        evidence(row)
    if next(it) != [b'sse4a', b'v1']:
        raise ValueError('missing SSE4a header')
    recipe = re.compile(rb'(?:[mdszf]|x[0-9a-f]{16})\Z')
    overrides = 0
    for f, n, p in itertools.product((b'ei', b'er', b'ii', b'ir'), range(64), range(64)):
        row = next(it)
        if len(row) < 8 or (len(row) - 8) % 5 or row[:4] != [b'sse4a', f, f'{n:02x}'.encode(), f'{p:02x}'.encode()]:
            raise ValueError('missing, malformed or misordered SSE4a row')
        if not all(recipe.fullmatch(word) for word in row[4:8]):
            raise ValueError('bad SSE4a recipe')
        prev = 0
        for i in range(8, len(row), 5):
            profile = int(row[i], 16)
            if not prev < profile < 26 or not all(recipe.fullmatch(word) for word in row[i+1:i+5]):
                raise ValueError('bad SSE4a override')
            prev = profile
            overrides += 1
        evidence(row)
    if next(it) != [b'sse4a', b'end']:
        raise ValueError('missing SSE4a footer')
    cursor = [start] * 2
    last_delta = {}
    counts = {b'R': 0, b'D': 0}
    complete = False
    for row in it:
        if row == [b'END']:
            complete = True
            break
        if len(row) != 7 or row[0] not in counts:
            raise ValueError('unknown result record')
        tag, mode, first, length, value, step = (int(s, 16) for s in row[1:])
        end = first + length
        if not start <= first < end <= start + count or max(value, step) >= 1 << 32:
            raise ValueError('result range out of domain')
        if row[0] == b'R':
            if tag >= 2 or mode != 0 or cursor[tag] != first:
                raise ValueError('noncontiguous baseline')
            cursor[tag] = end
        else:
            if tag >= 10 or mode >= 4 or first < last_delta.get((tag, mode), start):
                raise ValueError('overlapping or misordered override')
            last_delta[tag, mode] = end
        counts[row[0]] += 1
        result(row[0], tag, mode, first, length, value, step)
    if not complete or cursor != [start + count] * 2 or next(it, None) is not None:
        raise ValueError('missing footer, incomplete domain or trailing records')
    return signature, count, counts, overrides, raw_size, digest.hexdigest()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--test', action='store_true', help='validate but never accept a test-build header as Zen 2')
    opts = parser.parse_args()
    _, count, counts, overrides, raw_size, digest = validate(sys.stdin.buffer, opts.test)
    print(f"{'TEST ONLY' if opts.test else 'Zen 2 capture'}: {count} inputs per form/mode, {counts[b'R']} base runs, {counts[b'D']} override runs, {overrides} SSE4a overrides")
    print(f'{raw_size} bytes, SHA-256 {digest}')


if __name__ == '__main__':
    try:
        main()
    except (StopIteration, ValueError) as exc:
        sys.exit(f'invalid capture: {exc}')
