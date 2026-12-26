import os
import sys

out_dir = sys.argv[1] if len(sys.argv) > 1 else os.path.dirname(os.path.abspath(__file__))
FRAME = 40000000


def write(name, header, lines, cas=None):
    with open(os.path.join(out_dir, "script-%s.txt" % name), "w") as f:
        f.write("# machine %s\n" % header)
        if cas:
            f.write("# cas %s\n" % cas)
        f.write("\n".join(lines) + "\n")


def vram_all(base, n=1024, seed=0):
    return ["mw %04X %02X" % (base + i, (i + seed) & 0xFF) for i in range(n)]


def heartbeat(clear_port, rounds, mem=False):
    lines = []
    for _ in range(rounds):
        lines.append("poll 40000000 1000 m_irq cpu.m_irq_state")
        lines.append(("mr %s" if mem else "ir %s") % clear_port)
        lines.append("idle 2000")
        lines.append("state")
    return lines


def keys(base):
    lines = []
    for row in range(8):
        for bit in range(8):
            lines.append("key %d %d 1" % (row, bit))
            lines.append("idle 35000000")
            for a in (1 << row, 0xFF, (1 << row) | (1 << ((row + 3) % 8)), 0):
                lines.append("mr %04X" % (base + a))
            lines.append("key %d %d 0" % (row, bit))
    lines.append("key 0 0 1")
    lines.append("key 3 5 1")
    lines.append("key 7 7 1")
    lines.append("idle 35000000")
    for a in range(0, 0x100):
        lines.append("mr %04X" % (base + a))
    for r, b in ((0, 0), (3, 5), (7, 7)):
        lines.append("key %d %d 0" % (r, b))
    lines.append("idle 35000000")
    return lines


def m1():
    lines = ["config 80 80", "state"]
    lines += ["mrange 0000 37FF 7", "mrange 37E0 37EF", "mfill 4000 FFFF 11", "mrange 4000 FFFF 5"]
    lines += keys(0x3800)
    lines += vram_all(0x3C00)
    lines += ["ow FF 00", "idle %d" % FRAME, "pix", "ow FF 08", "idle %d" % FRAME, "pix", "ir FF", "state", "ow FF 00"]
    lines += vram_all(0x3C00, seed=0x80)
    lines += ["idle %d" % FRAME, "pix"]
    lines += heartbeat("37E0", 8, mem=True)
    lines += ["mr 37E0", "mr 37E0", "idle 2000", "state"]
    write("m1", "trs80l2 variant idle args", lines)


def m3():
    lines = ["config 80 80", "state", "mrange 0000 37FF 7", "mrange 37E0 37EF", "mfill 4000 FFFF 22", "mrange 4000 FFFF 5"]
    lines += keys(0x3800)
    lines += ["ow E0 00", "ow E4 00", "idle 70000000", "state"]
    lines += ["ow E0 04", "state"] + heartbeat("EC", 8)
    lines += ["ow E0 FF", "state", "ir E0", "ir E0", "ir EC", "ir E0", "idle 2000", "state"]
    lines += ["ow E0 00", "poll 70000000 1000 m_irq cpu.m_irq_state", "ow E0 04", "state", "ir E0", "ir EC", "ir E0",
              "state"]
    fdc = "idle 200000"
    lines += ["ow E4 C0", "state", "ow F0 D8", fdc, "state", "ir E4", "state", "ir E4", "ow F0 D0", fdc, "ir E4", "ir F0",
              "state"]
    lines += ["ow E4 00", "ow F0 D8", fdc, "state", "ow E4 80", "state", "ir E4", "state", "ir F0", fdc, "state"]
    lines += ["ow F4 41", "state", "ow F4 01", "state", "ow F4 C1", "state", "ow F0 D8", fdc, "state", "ow F4 41",
              "state"]
    lines += ["ow F0 D0", fdc, "ir F0", "ow F4 41", "state", "poll 3000000 1000 m_wait", "state", "ow F4 00", "state"]
    lines += ["ow E4 40", "ow F4 01", "poll 4000000000 100000 m_nmi_data", "ir E4", "state"]
    write("m3", "trs80m3 variant idle args", lines)


def m3video():
    lines = vram_all(0x3C00)
    for ec in (0x00, 0x04, 0x08, 0x0C):
        lines += ["ow EC %02X" % ec, "idle %d" % FRAME, "pix", "state"]
    lines += vram_all(0x3C00, seed=0x40)
    for ec in (0x00, 0x08):
        lines += ["ow EC %02X" % ec, "idle %d" % FRAME, "pix"]
    lines += ["ow FF 00", "ir FF", "ow FF 01", "ir FF", "ow FF 02", "ir FF", "ow FF 03", "ir FF", "ow EC 7E", "ir FF",
              "state", "ow EC 00", "ir FF", "state"]
    write("m3video", "trs80m3 variant idle args", lines)


def m4video():
    lines = ["ow 84 00"]
    lines += vram_all(0x3C00)
    lines += ["ow 84 80"] + vram_all(0x3C00, seed=0x55)
    for op, ec in ((0x00, 0x00), (0x80, 0x00), (0x08, 0x00), (0x88, 0x00), (0x04, 0x00), (0x84, 0x00), (0x8C, 0x00),
                   (0x04, 0x04), (0x0C, 0x08), (0x84, 0x0C), (0x00, 0x04)):
        lines += ["ow 84 %02X" % op, "ow EC %02X" % ec, "idle %d" % FRAME, "pix", "state"]
    for reg, val in ((12, 0x01), (13, 0x23), (12, 0x00), (13, 0x40)):
        lines += ["ow 88 %02X" % reg, "ow 89 %02X" % val]
        lines += ["ow 84 84", "ow EC 00", "idle %d" % FRAME, "pix", "ow 84 00", "idle %d" % FRAME, "pix"]
    write("m4video", "trs80m4 variant idle args", lines)


def m4map(ram):
    lines = ["state"]
    for op in range(0, 0x80):
        if op & 0x0C:
            continue
        lines += ["ow 84 %02X" % op, "mfill 0000 FFFF %02X" % op]
    for op in range(0, 0x80):
        if op & 0x0C:
            continue
        lines += ["ow 84 %02X" % op, "mrange 0000 FFFF 3"]
    lines += ["ow 84 00", "mrange 37E0 37EF", "ow 84 02"]
    lines += keys(0xF400)
    lines += ["ow 84 00"]
    write("m4map%d" % ram, "trs80m4 variant idle args", lines)


def m4rtc():
    lines = ["ow E0 04", "state"] + heartbeat("EC", 4)
    lines += ["ow EC 40", "state"] + heartbeat("EC", 8)
    lines += ["ow EC 00", "state"] + heartbeat("EC", 4)
    write("m4rtc", "trs80m4 variant idle args", lines)


def cas(name, machine, kind, setup, names, dur):
    lines = ["tape"] + setup + ["poll %d 2000 %s" % (dur, " ".join(names)), "state"]
    write(name, "%s variant idle args" % machine, lines, kind)


cas("l1cas", "trs80", "250", ["ow FF 04"], ["cass", "m_cassette_data"], 2600000000)
cas("m1cas", "trs80l2", "500", ["ow FF 04"], ["cass", "m_cassette_data"], 1600000000)
cas("m3cas500", "trs80m3", "500", ["ow E0 00", "ow EC 02"], ["cass", "m_cassette_data"], 1600000000)
cas("m3cas", "trs80m3", "1500", ["ow E0 03", "ow EC 02"], ["cass", "m_cassette_data", "m_irq"], 700000000)
m1()
m3()
m3video()
m4video()
m4map(64)
m4rtc()
