"""Make a homebrew GCM and an analysis DOL covering both PPC images."""
from pathlib import Path
from struct import pack, pack_into, unpack_from


def add_section(dol, slots, addr, contents):
    for slot in slots:
        if not unpack_from('>I', dol, 0x90 + 4 * slot)[0]:
            for base, value in ((0, len(dol)), (0x48, addr), (0x90, len(contents))):
                pack_into('>I', dol, base + 4 * slot, value)
            dol.extend(contents)
            return
    raise ValueError('no free DOL section')


def main():
    loader = Path('loader.bin').read_bytes()
    symbols = {name: int(pc, 16) for pc, kind, name in
               (line.split() for line in Path('loader.sym').read_text().splitlines()) if kind == 'T'}
    dol = bytearray(Path('main.dol').read_bytes())
    dol_at = 0x10000
    fst = (dol_at + len(dol) + 2047) & ~2047
    data = fst + 2048
    assert len(loader) + 0x2460 <= dol_at
    image = bytearray(data + 2048)
    image[:6] = b'GN4E01'
    pack_into('>I', image, 28, 0xc2339f3d)
    image[32:41] = b'flipperN4'
    pack_into('>4I', image, 0x420, dol_at, fst, 32, 32)
    pack_into('>12s4xIII', image, 0x2440, b'2026/12/14', symbols['entry'], len(loader), 0)
    image[0x2460:0x2460 + len(loader)] = loader
    image[dol_at:dol_at + len(dol)] = dol
    pack_into('>6I8s', image, fst, 0x01000000, 0, 2, 1, data, 32, b'\0n4.txt\0')
    image[data:data + 11] = b'relift-disc'
    Path('disc.gcm').write_bytes(image)
    # Discovery roots only. BS2 must load these bytes from the disc at run time.
    text = Path('text.bin').read_bytes()
    assert loader.startswith(text)
    add_section(dol, range(7), 0x81200000, text)
    add_section(dol, range(7, 18), 0x81200000 + len(text), loader[len(text):])
    add_section(dol, range(7, 18), 0x81212020,
                pack('>4I', *(symbols[k] for k in ('entry', 'init', 'load', 'finish'))))
    Path('lift.dol').write_bytes(dol)


if __name__ == '__main__':
    main()
