"""Hash little-endian stereo samples split by actual guest VBlanks."""
import hashlib
import pathlib
import sys

prefix = sys.argv[1]
raw = pathlib.Path(prefix + '.pcm').read_bytes()
last = frame = sound = nonzero = 0
for line in pathlib.Path(prefix + '.log').read_text().splitlines():
    if not line.startswith('pcm '):
        continue
    n, end, keys = map(int, line.split()[1:])
    assert n == frame + 1 and last < end <= len(raw) // 4
    block = raw[4*last:4*end]
    nonzero += sum(word != 0 for word in memoryview(block).cast('I'))
    sound += any(block)
    print(n, end - last, hashlib.sha256(block).hexdigest())
    frame, last = n, end
assert frame == int(sys.argv[2]) and last * 4 == len(raw) and sound and nonzero
print(f'{frame} vblanks, {sound} with audio, {last} pairs, {nonzero} nonzero, {keys} nonzero KON writes', file=sys.stderr)
