"""Check 1280x800 light, DPR 1 pad.gb running screenshots (no pad overlay).

Run: python picture.py chromium.png firefox.png (requires Pillow).
"""
import hashlib
import sys
from PIL import Image


def indices(src, dst):
    return [((2 * i + 1) * src) // (2 * dst) for i in range(dst)]


def check(path):
    with Image.open(path) as shot:
        assert shot.size == (1280, 800)
        crop = shot.convert('RGB').crop((291, 81, 989, 710))
    w, h = crop.size
    # Sample only unambiguous interior pixels, and verify against the known
    # pad.gb frame so a blank or stale picture cannot pass by construction.
    pixels = crop.load()
    source = [[pixels[x, y] for x in indices(w, 160)] for y in indices(h, 144)]
    rgb = bytes(c for row in source for pixel in row for c in pixel)
    if hashlib.sha256(rgb).hexdigest() != 'a39be680d22c35e96e8711e3a358ce92d99b79de8ae2377265cf8343d505eb52':
        raise ValueError(f'{path}: not the expected pad.gb frame')
    xs = indices(160, w)
    errors = sum(pixels[x, y] != source[sy][sx]
                 for y, sy in enumerate(indices(144, h)) for x, sx in enumerate(xs))
    print(path, hashlib.sha256(crop.tobytes()).hexdigest(), errors, 'wrong RGB pixels')
    return errors


if __name__ == '__main__':
    if not sys.argv[1:]:
        sys.exit(__doc__)
    sys.exit(int(sum(map(check, sys.argv[1:])) != 0))
