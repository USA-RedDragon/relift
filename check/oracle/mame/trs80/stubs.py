import os
import sys
import xml.etree.ElementTree as et

IDLE = {0x0000: bytes.fromhex("F3310020"), 0x0004: b"\x18\xFE", 0x0038: b"\x76", 0x0066: b"\x76"}
SPIN = {
    0x0000: bytes.fromhex("F3310020" "3A0040" "FEA5" "20F9" "C30140"),
    0x0038: bytes.fromhex("C30041"),
    0x0066: bytes.fromhex("C30042"),
}


def rom_image(size, variant):
    data = bytearray(((a * 7 + 3) ^ (a >> 8)) & 0xFF for a in range(size))
    for at, b in (SPIN if variant == "spin" else IDLE).items():
        data[at:at + len(b)] = b
    return bytes(data)


def chargen_image(size):
    return bytes(((i * 29) ^ ((i >> 3) * 7) ^ (i >> 7)) & 0xFF for i in range(size))


def main():
    xml_path, rom_dir, out_dir, variant = sys.argv[1:5]
    root = et.parse(xml_path).getroot()
    rom = rom_image(0x10000, variant)
    chargen = chargen_image(0x1000)
    for m in root.findall("machine"):
        d = os.path.join(rom_dir, m.get("name"))
        os.makedirs(d, exist_ok=True)
        for r in m.findall("rom"):
            if r.get("status") == "nodump" or r.get("size") is None:
                continue
            size = int(r.get("size"))
            off = int(r.get("offset", "0"), 16)
            region = r.get("region")
            if region == "maincpu":
                data = rom[off:off + size]
            elif region == "chargen":
                data = chargen[off:off + size]
            else:
                data = bytes([0xF3, 0x76]) * (size // 2)
            with open(os.path.join(d, r.get("name")), "wb") as f:
                f.write(data)
    with open(os.path.join(out_dir, "rom-%s.bin" % variant), "wb") as f:
        f.write(rom[:0x3800])
    with open(os.path.join(out_dir, "chargen.bin"), "wb") as f:
        f.write(chargen[:0x800])


main()
