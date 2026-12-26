import os
import sys

L = []


def op(*a):
    L.append(" ".join(str(x) for x in a))


def t(ns):
    op("t", ns)


def tk(ns):
    op("tk", max(1, round(ns / 838.095)))


def pit_program(ch, mode, n, rw=3, bcd=0):
    op("w", 0x43, (ch << 6) | (rw << 4) | (mode << 1) | bcd)
    port = 0x40 + ch
    if rw in (1, 3):
        op("w", port, n & 0xFF)
    if rw in (2, 3):
        op("w", port, (n >> 8) & 0xFF)


def pit_latch_read(ch, rw, period):
    op("w", 0x43, ch << 6)
    op("rc", ch, rw, period)


def pit_live_read(ch, rw, period):
    op("rc", ch, rw, period)


def pit_trace(ch, mode, n, rw=3, bcd=0, samples=24, step=1000, gate_events=None, out2=False):
    gate_events = gate_events or {}
    pit_program(ch, mode, n, rw, bcd)
    period = 0
    if mode in (2, 3, 6, 7):
        period = n if n else (10000 if bcd else 65536)
    for i in range(samples):
        tk(step)
        if i in gate_events:
            op("w", 0x61, gate_events[i])
        if i % 3 == 2:
            pit_live_read(ch, rw, period)
        else:
            pit_latch_read(ch, rw, period)
        if out2:
            op("r", 0x62, 0x20)


def pit_section():
    op("w", 0x63, 0x99)
    op("w", 0x61, 0x00)
    tk(1000)
    for mode in range(6):
        pit_trace(0, mode, 21 + mode, samples=24, step=1000)
        tk(100000)
    for mode in range(6):
        pit_trace(1, mode, 18, samples=12, step=1300)
        tk(100000)
    for mode in range(6):
        ev = {6: 0x00, 8: 0x01, 18: 0x00, 20: 0x01}
        op("w", 0x61, 0x00)
        pit_trace(2, mode, 15, samples=30, step=700, gate_events={0: 0x01, **{k: v for k, v in ev.items()}}, out2=True)
        tk(100000)
    for mode in (2, 3):
        pit_trace(0, mode, 1, samples=10, step=900)
        pit_trace(0, mode, 2, samples=10, step=900)
        pit_trace(0, mode, 3, samples=10, step=900)
    pit_trace(0, 0, 0, samples=12, step=900)
    pit_trace(0, 2, 0x0123, bcd=1, samples=12, step=3100)
    pit_trace(0, 0, 0x0123, bcd=1, samples=12, step=3100)
    pit_trace(0, 3, 0x0200, rw=2, samples=8, step=1700)
    pit_trace(0, 2, 0x0030, rw=1, samples=16, step=1700)
    pit_trace(0, 0, 0x4000, samples=10, step=50000)
    pit_trace(1, 3, 0x1000, samples=10, step=77777)
    for ch in (0, 1):
        pit_program(ch, 2, 100)
        tk(5000)
        op("w", 0x43, ch << 6)
        op("w", 0x43, ch << 6)
        pit_live_read(ch, 3, 100)
        tk(3000)
        pit_live_read(ch, 3, 100)
        pit_latch_read(ch, 3, 100)
        tk(3000)
        pit_latch_read(ch, 3, 100)
    pit_program(0, 2, 60)
    tk(20000)
    op("w", 0x40, 90)
    op("w", 0x40, 0)
    for i in range(14):
        tk(3000)
        pit_latch_read(0, 3, 90)
    pit_program(0, 0, 50)
    tk(10000)
    op("w", 0x40, 0x80)
    op("w", 0x40, 0x00)
    for i in range(10):
        tk(2000)
        pit_latch_read(0, 3, 0)
    pit_program(0, 3, 40)
    tk(7000)
    op("w", 0x40, 70)
    op("w", 0x40, 0)
    for i in range(24):
        tk(1500)
        pit_latch_read(0, 3, 70)
    pit_program(0, 2, 0xFFFF)
    pit_program(1, 2, 0xFFFF)
    tk(1000)


def fire(count=4):
    op("w", 0x43, 0x30)
    op("w", 0x40, count)
    op("w", 0x40, 0)
    tk(count + 60)


def pic_state(tag):
    op("note", tag)
    op("w", 0x20, 0x0A)
    op("r", 0x20, 0xFF)
    op("w", 0x20, 0x0B)
    op("r", 0x20, 0xFF)
    op("r", 0x21, 0xFF)
    op("mr", 0x808)


def pic_init(icw1, icw4):
    op("w", 0x21, 0xFF)
    op("w", 0x20, icw1)
    op("w", 0x21, 0x08)
    op("w", 0x21, icw4)
    op("w", 0x21, 0xFE)


def pic_section():
    op("park", "x86", "cli")
    pic_init(0x13, 0x09)
    pic_state("idle")
    fire()
    pic_state("fire cli")
    op("park", "x86", "sti")
    pic_state("fire sti taken")
    op("w", 0x20, 0x20)
    pic_state("nonspecific eoi")
    fire()
    pic_state("second fire")
    op("w", 0x20, 0x60)
    pic_state("specific eoi")
    fire()
    op("w", 0x20, 0xA0)
    pic_state("rotate on nonspecific eoi")
    op("w", 0x20, 0x0C)
    op("r", 0x20, 0xFF)
    fire()
    op("w", 0x20, 0xC3)
    op("w", 0x20, 0x0C)
    op("r", 0x20, 0xFF)
    pic_state("set priority")
    op("w", 0x20, 0x20)
    op("w", 0x20, 0xC7)
    fire()
    op("w", 0x20, 0x68)
    op("w", 0x21, 0xFF)
    pic_state("special mask mode, masked while in service")
    fire()
    pic_state("special mask second")
    op("w", 0x21, 0xFE)
    op("w", 0x20, 0x48)
    op("w", 0x20, 0x20)
    op("w", 0x20, 0x20)
    op("w", 0x20, 0x0A)
    op("w", 0x20, 0x0B)
    op("park", "x86", "cli")
    fire()
    op("w", 0x20, 0x0C)
    op("r", 0x20, 0xFF)
    op("w", 0x20, 0x0C)
    op("r", 0x20, 0xFF)
    pic_state("poll then acknowledged")
    op("w", 0x20, 0x20)
    op("park", "x86", "sti")
    pic_init(0x13, 0x0B)
    fire()
    pic_state("aeoi")
    pic_init(0x13, 0x09)
    pic_init(0x1B, 0x09)
    op("w", 0x43, 0x30)
    op("w", 0x40, 0x04)
    op("w", 0x40, 0x00)
    tk(70)
    pic_state("level trigger first")
    op("w", 0x20, 0x20)
    tk(70)
    pic_state("level trigger re-raised while held high")
    op("w", 0x43, 0x30)
    op("w", 0x40, 0xFF)
    op("w", 0x40, 0xFF)
    tk(10)
    op("w", 0x20, 0x20)
    pic_state("level trigger line low")
    op("park", "x86", "cli")
    pic_init(0x13, 0x09)
    op("w", 0x21, 0xFF)


def dma_xfer(tag, ch, mode_byte, addr, count, page, init=0xAA, request=True, command=0, unmask=True, fill=32):
    op("note", tag)
    op("w", 0x0D, 0)
    op("w", 0x08, command)
    op("w", 0x83, page)
    op("w", 0x0B, mode_byte | ch)
    op("w", 0x0C, 0)
    op("w", 2 * ch, addr & 0xFF)
    op("w", 2 * ch, addr >> 8)
    op("w", 2 * ch + 1, count & 0xFF)
    op("w", 2 * ch + 1, count >> 8)
    start = (page << 16) | (addr & 0xFFF0)
    start = max(start - 16, 0)
    op("mfill", start, fill + 32, init)
    if unmask:
        op("w", 0x0A, ch)
    if request:
        op("w", 0x09, 0x04 | ch)
    t(300000)
    op("r", 0x08, 0x0F)
    op("mdump", start, fill + 32)
    op("w", 0x0C, 0)
    op("r", 2 * ch, 0xFF)
    op("r", 2 * ch, 0xFF)
    op("r", 2 * ch + 1, 0xFF)
    op("r", 2 * ch + 1, 0xFF)
    op("r", 0x08, 0x0F)


def dma_section():
    op("w", 0x43, 0x70)
    op("w", 0x41, 0xFF)
    op("w", 0x41, 0xFF)
    op("w", 0x0D, 0)
    op("r", 0x08, 0x0F)
    for ch in (1, 2, 3):
        op("w", 0x0C, 0)
        op("w", 2 * ch, 0x34 + ch)
        op("w", 2 * ch, 0x12 + ch)
        op("w", 2 * ch + 1, 0x0F)
        op("w", 2 * ch + 1, 0x00 + ch)
        op("r", 2 * ch, 0xFF)
        op("r", 2 * ch, 0xFF)
        op("r", 2 * ch + 1, 0xFF)
        op("r", 2 * ch + 1, 0xFF)
        op("w", 0x0C, 0)
        op("r", 2 * ch + 1, 0xFF)
        op("w", 2 * ch + 1, 0x77)
        op("r", 2 * ch + 1, 0xFF)
        op("r", 2 * ch, 0xFF)
        op("w", 0x0C, 0)
        op("r", 2 * ch, 0xFF)
        op("r", 2 * ch, 0xFF)
        op("r", 2 * ch + 1, 0xFF)
        op("r", 2 * ch + 1, 0xFF)
    op("r", 0x08, 0x0F)
    op("w", 0x0D, 0)
    for ch in (1, 2, 3):
        op("r", 2 * ch, 0xFF)
        op("r", 2 * ch, 0xFF)
        op("r", 2 * ch + 1, 0xFF)
    op("w", 0x0F, 0x0F)
    op("w", 0x0E, 0)
    op("w", 0x0A, 0x05)
    op("w", 0x0F, 0x00)
    op("w", 0x0F, 0x0E)
    dma_xfer("single write inc", 1, 0x44, 0x0100, 7, 2)
    dma_xfer("single write inc count0", 1, 0x44, 0x0200, 0, 2)
    dma_xfer("single write dec", 1, 0x64, 0x0140, 7, 2)
    dma_xfer("block write inc", 1, 0x84, 0x0300, 15, 2)
    dma_xfer("demand write inc", 1, 0x04, 0x0400, 9, 2)
    dma_xfer("single write auto masked", 1, 0x54, 0x0500, 3, 2, request=False)
    dma_xfer("block write auto masked", 1, 0x94, 0x0600, 3, 2, request=False)
    dma_xfer("single read inc", 1, 0x48, 0x0700, 7, 2)
    dma_xfer("single verify inc", 1, 0x40, 0x0800, 7, 2)
    dma_xfer("block write page3", 1, 0x84, 0x0900, 11, 3)
    dma_xfer("block write wrap", 1, 0x84, 0xFFFC, 7, 4)
    dma_xfer("block write dec wrap", 1, 0xA4, 0x0002, 7, 4)
    dma_xfer("block write masked", 1, 0x84, 0x0A00, 7, 2, unmask=False)
    dma_xfer("block write disabled", 1, 0x84, 0x0B00, 7, 2, command=0x04)
    dma_xfer("block write fixed priority", 1, 0x84, 0x0C00, 7, 2, command=0x00)
    dma_xfer("block write rotating priority", 1, 0x84, 0x0D00, 7, 2, command=0x10)


def xt():
    op("cpu", ":maincpu")
    op("park", "x86", "cli")
    t(2000000)
    op("align", 0)
    pit_section()
    t(10000)
    dma_section()
    t(10000)
    pic_section()



def LL(*a):
    op(*a)
    op("lines")


def irq_state(tag, vectors=(0x809, 0x80B, 0x80C)):
    op("note", tag)
    op("w", 0x20, 0x0A)
    op("r", 0x20, 0xFF)
    op("w", 0x20, 0x0B)
    op("r", 0x20, 0xFF)
    op("r", 0x21, 0xFF)
    for v in vectors:
        op("mr", v)
    op("lines")


def settle(n, step=100000):
    for _ in range(n):
        t(step)
        op("lines")


def irq_reset(icw1, mask):
    op("park", "x86", "cli")
    op("w", 0x21, 0xFF)
    op("w", 0x20, icw1)
    op("w", 0x21, 0x08)
    op("w", 0x21, 0x09)
    op("w", 0x21, mask)
    op("lines")


def cli_wait():
    op("park", "x86", "cli")
    t(5000)


def sti_wait():
    op("park", "x86", "sti")
    op("lines")
    settle(2, 20000)


def uart_section(base, tag):
    op("note", tag)
    LL("w", base + 3, 0x83)
    LL("w", base, 12)
    LL("w", base + 1, 0)
    LL("w", base + 3, 0x03)
    LL("w", base + 4, 0x08)
    irq_state(tag + " idle")
    LL("w", base + 1, 0x02)
    settle(2, 20000)
    irq_state(tag + " thre enabled, cli")
    sti_wait()
    irq_state(tag + " thre taken")
    LL("r", base + 2, 0)
    irq_state(tag + " iir read clears thre")
    LL("w", 0x20, 0x20)
    irq_state(tag + " eoi")
    cli_wait()
    LL("w", base, 0x41)
    settle(3, 200000)
    irq_state(tag + " thr write: thre returns, cli")
    sti_wait()
    irq_state(tag + " thr write: taken")
    LL("r", base + 2, 0)
    LL("w", 0x20, 0x20)
    LL("w", base + 1, 0x00)
    settle(1, 1000000)
    LL("w", base + 4, 0x18)
    LL("w", base + 1, 0x01)
    cli_wait()
    LL("w", base, 0x55)
    settle(14, 100000)
    irq_state(tag + " loopback byte received, cli")
    sti_wait()
    irq_state(tag + " loopback byte taken")
    LL("r", base, 0)
    irq_state(tag + " rbr read clears rda")
    LL("w", 0x20, 0x20)
    irq_state(tag + " eoi after rda")
    LL("w", base + 1, 0x08)
    LL("r", base + 6, 0)
    LL("w", base + 4, 0x11)
    settle(2, 20000)
    irq_state(tag + " modem status after dtr in loopback")
    LL("r", base + 6, 0)
    irq_state(tag + " msr read drops the line")
    LL("w", 0x20, 0x20)
    LL("w", base + 4, 0x13)
    settle(2, 20000)
    LL("r", base + 6, 0)
    LL("w", base + 1, 0x00)
    LL("w", base + 4, 0x00)
    LL("w", 0x20, 0x20)
    cli_wait()
    LL("w", base + 1, 0x02)
    LL("w", 0x20, 0x0C)
    LL("r", 0x20, 0xFF)
    irq_state(tag + " polled with the cpu masked")
    LL("w", 0x20, 0x20)
    LL("r", base + 2, 0)
    LL("w", base + 1, 0x00)
    LL("w", base + 4, 0x00)
    irq_state(tag + " poll done")


def kbd_section(first=0xA5, second=0x3C):
    op("note", "keyboard")
    cli_wait()
    LL("w", 0x61, 0xC0)
    irq_state("kbd idle, clear held")
    LL("w", 0x61, 0x40)
    op("kbprog", first)
    settle(40, 20000)
    irq_state("kbd byte shifted in, cli")
    LL("r", 0x60, 0)
    sti_wait()
    irq_state("kbd irq taken")
    LL("w", 0x20, 0x20)
    irq_state("kbd eoi, line still high")
    LL("w", 0x61, 0xC0)
    irq_state("kbd clear drops the line")
    cli_wait()
    LL("w", 0x61, 0x40)
    op("kbprog", second)
    settle(40, 20000)
    irq_state("kbd second byte, cli")
    LL("r", 0x60, 0)
    LL("w", 0x61, 0xC0)
    LL("w", 0x21, 0xE7)
    LL("w", 0x61, 0x40)
    op("kbprog", first)
    settle(40, 20000)
    irq_state("kbd masked, request held")
    LL("w", 0x21, 0xE5)
    sti_wait()
    irq_state("kbd unmasked and taken")
    LL("w", 0x20, 0x20)
    LL("w", 0x61, 0xC0)
    cli_wait()


def irq():
    op("cpu", ":maincpu")
    op("park", "x86", "cli")
    t(5000)
    t(2000000)
    op("w", 0x63, 0x99)
    irq_reset(0x13, 0xE5)
    uart_section(0x3F8, "com1 ir4")
    irq_reset(0x13, 0xE5)
    uart_section(0x2F8, "com2 ir3")
    irq_reset(0x13, 0xE5)
    kbd_section()
    irq_reset(0x1B, 0xE5)
    uart_section(0x3F8, "com1 ir4 level")
    irq_reset(0x1B, 0xE5)
    kbd_section()
    op("w", 0x21, 0xFF)


def ppi_section():
    op("cpu", ":maincpu")
    op("park", "z80", "0xC000")
    op("cpu", ":subcpu")
    op("park", "z80", "0x8000")
    t(1000000)
    op("w", 0x11, 0xFF)
    op("w", 0x10, 0x13)
    op("w", 0x11, 0x08)
    op("w", 0x11, 0x09)
    op("w", 0x11, 0xFF)
    op("w", 0x10, 0x0A)
    op("r", 0x10, 0xFF)
    op("w", 0x11, 0xFE)

    def sub(*a):
        op("cpu", ":subcpu")
        op(*a)

    def main(*a):
        op("cpu", ":maincpu")
        op(*a)

    def status(tag):
        op("note", tag)
        main("r", 0x42, 0xFF)
        sub("r", 0x22, 0xFF)
        sub("w", 0x10, 0x0A)
        sub("r", 0x10, 0xFF)
        sub("w", 0x10, 0x0B)
        sub("r", 0x10, 0xFF)
        sub("w", 0x10, 0x0A)

    op("note", "mode0 baseline")
    main("w", 0x43, 0x80)
    sub("w", 0x23, 0x80)
    main("w", 0x40, 0x5A)
    main("w", 0x41, 0xA5)
    sub("w", 0x20, 0x33)
    sub("w", 0x21, 0xCC)
    main("r", 0x40, 0xFF)
    main("r", 0x41, 0xFF)
    main("r", 0x42, 0xFF)
    sub("r", 0x20, 0xFF)
    sub("r", 0x21, 0xFF)
    sub("r", 0x22, 0xFF)
    main("w", 0x42, 0xFF)
    main("r", 0x42, 0xFF)
    sub("w", 0x22, 0x0A)
    sub("r", 0x22, 0xFF)
    for bit in range(8):
        main("w", 0x43, (bit << 1) | 1)
        main("r", 0x42, 0xFF)
        main("w", 0x43, bit << 1)
        main("r", 0x42, 0xFF)
    main("w", 0x43, 0x9B)
    main("r", 0x42, 0xFF)
    main("r", 0x40, 0xFF)
    main("r", 0x41, 0xFF)

    op("note", "main mode1 out A -> sub mode1 in A")
    sub("w", 0x23, 0xB0)
    main("w", 0x43, 0xA0)
    status("after mode set")
    sub("w", 0x23, 0x09)
    main("w", 0x43, 0x0D)
    status("inte set")
    main("w", 0x40, 0x42)
    status("byte 1 sent")
    sub("r", 0x20, 0xFF)
    status("byte 1 read")
    main("w", 0x40, 0x43)
    main("w", 0x40, 0x44)
    status("byte 2,3 sent")
    sub("r", 0x20, 0xFF)
    status("read")
    sub("r", 0x20, 0xFF)
    status("read again")
    main("w", 0x40, 0x45)
    sub("w", 0x23, 0x08)
    status("sub inte off")
    sub("w", 0x23, 0x09)
    status("sub inte on")
    sub("r", 0x20, 0xFF)
    main("w", 0x43, 0x0C)
    main("w", 0x40, 0x46)
    status("main inte off")
    sub("r", 0x20, 0xFF)
    status("main inte off read")
    main("w", 0x43, 0x0D)
    status("main inte on")
    main("w", 0x40, 0x47)
    sub("r", 0x20, 0xFF)
    status("again")
    main("w", 0x42, 0x30)
    sub("w", 0x22, 0xC0)
    status("port c writes")
    main("w", 0x43, 0x80)
    sub("w", 0x23, 0x80)
    status("reset")

    op("note", "sub mode1 out B -> main mode1 in B")
    main("w", 0x43, 0x86)
    sub("w", 0x23, 0x84)
    status("mode set b")
    main("w", 0x43, 0x05)
    sub("w", 0x23, 0x05)
    status("inte b")
    sub("w", 0x21, 0x81)
    status("sub wrote B")
    main("r", 0x41, 0xFF)
    status("main read B")
    sub("w", 0x21, 0x82)
    sub("w", 0x21, 0x83)
    status("two writes")
    main("r", 0x41, 0xFF)
    status("read")
    main("r", 0x41, 0xFF)
    status("read2")
    main("w", 0x43, 0x04)
    sub("w", 0x21, 0x84)
    status("main inte b off")
    main("r", 0x41, 0xFF)
    status("read")
    sub("w", 0x23, 0x04)
    main("w", 0x43, 0x05)
    status("sub inte b off")
    main("w", 0x43, 0x80)
    sub("w", 0x23, 0x80)

    op("note", "main mode1 out A -> sub mode2")
    sub("w", 0x23, 0xC0)
    main("w", 0x43, 0xA0)
    status("mode set")
    sub("w", 0x23, 0x09)
    sub("w", 0x23, 0x0D)
    main("w", 0x43, 0x0D)
    status("inte")
    main("w", 0x40, 0x51)
    status("rx")
    sub("r", 0x20, 0xFF)
    status("rx read")
    sub("w", 0x20, 0x61)
    status("sub write")
    sub("w", 0x23, 0x0C)
    status("inte1 off")
    sub("w", 0x23, 0x08)
    status("inte2 off")
    sub("w", 0x23, 0x09)
    status("inte2 on")
    main("w", 0x40, 0x52)
    main("w", 0x40, 0x53)
    sub("r", 0x20, 0xFF)
    sub("r", 0x20, 0xFF)
    status("rx2")
    sub("w", 0x22, 0x07)
    status("lower C bits")
    sub("w", 0x23, 0xC1)
    status("lower input")
    sub("w", 0x23, 0xC0)
    status("mode again")

    op("note", "sub mode1 in A both directions of group B")
    main("w", 0x43, 0x80)
    sub("w", 0x23, 0xB6)
    main("w", 0x43, 0x84)
    status("sub in A in B, main out B")
    sub("w", 0x23, 0x05)
    sub("w", 0x23, 0x09)
    main("w", 0x43, 0x05)
    main("w", 0x41, 0x6C)
    status("main wrote B")
    sub("r", 0x21, 0xFF)
    status("sub read B")
    main("w", 0x41, 0x6D)
    sub("r", 0x21, 0xFF)
    status("again")
    main("w", 0x40, 0x11)
    status("main A write in mode 0")
    sub("r", 0x20, 0xFF)
    main("w", 0x43, 0x80)
    sub("w", 0x23, 0x80)
    status("end")


def probe():
    op("cpu", ":maincpu")
    op("park", "x86", "cli")
    t(2000000)
    op("align", 0)
    op("w", 0x63, 0x99)
    op("w", 0x61, 0)
    op("w", 0x43, 0x30)
    op("w", 0x40, 100)
    op("w", 0x40, 0)
    for i in range(40):
        op("tk", 1)
        op("ra")
    op("w", 0x43, 0x34)
    op("w", 0x40, 100)
    op("w", 0x40, 0)
    for i in range(40):
        op("tk", 1)
        op("ra")
    op("w", 0x43, 0x30)
    op("w", 0x40, 100)
    op("w", 0x40, 0)
    for i in range(12):
        op("tk", 1)
        op("w", 0x43, 0)
        op("ra")
    for i in range(12):
        op("tk", 1)
        op("w", 0x43, 0)
        op("tk", 0)
        op("ra")
    for i in range(12):
        op("tk", 1)
        op("w", 0x43, 0)
        op("ra")
        op("ra")


def probe_ppi(lines):
    out = []
    cpu = ":maincpu"
    for l in lines:
        out.append(l)
        w = l.split()
        if w[0] == "cpu":
            cpu = w[1]
        elif w[0] == "w" and (0x20 <= int(w[1]) <= 0x23 or 0x40 <= int(w[1]) <= 0x43):
            out += ["cpu :subcpu", "r 34 255", "cpu :maincpu", "r 66 255", "cpu " + cpu]
    return out


def main():
    which = sys.argv[1]
    if which == "probe":
        probe()
        sys.stdout.write("\n".join(L) + "\n")
        return
    if which == "irq":
        irq()
        out = []
        for line in L:
            w = line.split()
            if w[0] in ("w", "r") and not (out and out[-1] == "lines"):
                out.append("lines")
            out.append(line)
        L[:] = out
    elif which == "xt":
        xt()
    else:
        ppi_section()
        if os.environ.get("PPI_PROBE", "1") == "1":
            L[:] = probe_ppi(L)
    sys.stdout.write("\n".join(L) + "\n")


main()
