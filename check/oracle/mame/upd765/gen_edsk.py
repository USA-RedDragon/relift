import struct
import sys


def pat(r, n=512):
    return bytes((r * 37 + i * 13 + 1) & 0xFF for i in range(n))


def track_block(cyl, sectors, gap3=84, filler=0xE5):
    tib = bytearray(256)
    tib[0:12] = b"Track-Info\r\n"
    tib[0x10] = cyl
    tib[0x11] = 0
    tib[0x12] = 1
    tib[0x13] = 2
    tib[0x14] = 2
    tib[0x15] = len(sectors)
    tib[0x16] = gap3
    tib[0x17] = filler
    body = bytearray()
    for i, (c, h, r, n, st1, st2, data) in enumerate(sectors):
        e = 0x18 + i * 8
        tib[e:e + 6] = bytes([c, h, r, n, st1, st2])
        tib[e + 6:e + 8] = struct.pack("<H", len(data))
        body += data
    out = bytes(tib) + bytes(body)
    if len(out) % 256:
        out += bytes(256 - len(out) % 256)
    return out


def main(path):
    tracks = []
    for c in range(5):
        if c == 3:
            secs = [
                (3, 0, 1, 2, 0, 0, pat(1)),
                (3, 0, 2, 2, 0, 0x40, pat(2)),
                (3, 0, 3, 2, 0, 0, pat(3)),
                (3, 0, 1, 2, 0, 0, pat(6)),
                (3, 0, 4, 2, 0x20, 0x20, pat(4)),
                (3, 0, 5, 2, 0x05, 0x01, b""),
            ]
        else:
            secs = [(c, 0, r, 2, 0, 0, pat(r)) for r in range(1, 10)]
        tracks.append(track_block(c, secs))
    head = bytearray(256)
    head[0:34] = b"EXTENDED CPC DSK File\r\nDisk-Info\r\n"
    head[0x22:0x30] = b"relift oracle\0"
    head[0x30] = len(tracks)
    head[0x31] = 1
    for i, t in enumerate(tracks):
        head[0x34 + i] = len(t) // 256
    with open(path, "wb") as f:
        f.write(bytes(head))
        for t in tracks:
            f.write(t)


if __name__ == "__main__":
    main(sys.argv[1])
