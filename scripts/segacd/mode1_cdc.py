"""Cartridge CDC calls (Mega-CD BIOS Manual §3-C, printed pp. 24–25).

ROMREAD starts playback, so a restart can move within the authored track.
Accept a short window around LBA 16, then require consecutive BCD headers
and matching data. A stopped decoder must discard its prepared sector and
stay empty. The raw LBA 16 transfer checks a correct EDC, eight reserved bytes and
276 authored sentinel bytes. These are not physical error-correction parity.
Repeat the same read with and without ACK over the same update interval.
Require the old header twice without ACK and the next header with ACK.
Persistent busy is inconclusive, not evidence that the decoder held data.
"""

from mode1_calls import SCRATCH, TIMED_OUT
from mode1_rom import (CDCACK, CDCREAD, CDCSTART, CDCSTAT, CDCSTOP, CDCTRN,
                       DATA, HEADER, ROMREAD, DataProgram)
from mode1_toc import media_main, prepare


def bcd(number):
    return (number // 10 << 4) | number % 10


def stage_decoder(project):
    prepare(project)
    data = (project / 'data.iso').read_bytes()
    with (project / 'data.bin').open('wb') as stream:
        for offset in range(0, len(data), 2048):
            seconds, frame = divmod(150 + offset // 2048, 75)
            prefix = bytes(1) + bytes([255]) * 10 + bytes((0, 0, bcd(seconds), bcd(frame), 1))
            sector = prefix + data[offset:offset + 2048]
            edc = 0
            for value in sector:
                edc ^= value
                for _ in range(8):
                    edc = (edc >> 1) ^ (0xD8018001 if edc & 1 else 0)
            stream.write(sector + edc.to_bytes(4, 'little') + bytes(8) + bytes((0x5A, 0xA5)) * 138)
    cue = project / 'tracks.cue'
    cue.write_text(cue.read_text('ascii').replace('data.iso', 'data.bin').replace('MODE1/2048', 'MODE1/2352'),
                   encoding='ascii')


class Decoder(DataProgram):
    def cd(self, selector, **args):
        if CDCSTART <= selector <= CDCACK:
            self.emit(0x7000)
            args.setdefault('d1', 0)
            args.setdefault('entry_carry', False)
        super().cd(selector, **args)

    def empty(self):
        self.cd(CDCSTAT, carry=True)
        self.emit(0x31FC, 0x0300, 0x8004)
        self.cd(CDCREAD, carry=True)

    def restart_frame(self, first):
        self.wait_ready()
        self.emit(0x31FC, 0x0300, 0x8004)
        self.cd(CDCREAD, carry=False)
        self.emit(0x2600, 0x0280, 0xFFFF, 0x00FF, 0x0C80, 2, 1)
        self.branch_on_mismatch()
        self.emit(0x3803, 0xE04C, 0x3404, 0x0242, 15, 0x0C42, 9)
        self.branch_on_mismatch(0x6200)
        self.emit(0xE84C, 0xC8FC, 10, 0xD842)
        if first:
            self.emit(0x0C44, 12)
            self.branch_on_mismatch(0x6500)
            self.emit(0x0C44, 31)
            self.branch_on_mismatch(0x6200)
            self.emit(0x3C04, 0x5246)
        else:
            self.emit(0xB846)
            self.branch_on_mismatch()
        self.guards(DATA, 0x920)
        self.guards(HEADER, 4)
        self.store(DATA, 0xFFFF)
        self.store(HEADER, 0xFFFF)
        self.cd(CDCTRN, a0=DATA, a1=HEADER, carry=False)
        self.address(0, DATA + 0x920)
        self.address(1, HEADER + 4)
        self.guards(DATA, 0x920, verify=True)
        self.guards(HEADER, 4, verify=True)
        self.emit(0xB6B9, HEADER >> 16, HEADER)
        self.branch_on_mismatch()
        self.emit(0x3404, 0xE14A, 0x1404, 0x41F9, DATA >> 16, DATA, 0x3A3C, 1023, 0xB458)
        self.branch_on_mismatch()
        self.emit(0x51CD, 0xFFF8)
        self.cd(CDCACK)

    def tail(self):
        self.memory(DATA + 2048, 0xB00A)
        self.memory(DATA + 2050, 0x1CCB)
        self.check_bytes(DATA + 2052, bytes(8))
        self.emit(0x41F9, DATA >> 16, DATA + 2060, 0x3A3C, 137, 0x0C58, 0x5AA5)
        self.branch_on_mismatch()
        self.emit(0x51CD, 0xFFF6)

    def observe_header(self, expected):
        for _ in range(2):
            self.wait_for_update()
            self.emit(0x3E3C, 3)
            retry = len(self.code)
            self.emit(0x31FC, 0x0300, 0x8004)
            self.cd(CDCREAD, entry_carry=True)
            self.emit(0x6408, 0x51CF, 2 * (retry - len(self.code) - 2), 0x6000, 0)
            self.branches.append((len(self.code) - 1, TIMED_OUT))
            self.emit(0x0C80, 2, expected)
            self.branch_on_mismatch()


def decoder_case(selected):
    p = Decoder()
    p.initialize()
    if selected in (CDCSTAT, CDCREAD):
        p.cd(CDCSTOP)
        p.start()
        p.empty()
    p.write(SCRATCH, (16).to_bytes(4, 'big'))
    p.cd(ROMREAD, a0=SCRATCH)
    if selected in (CDCSTART, CDCSTOP):
        p.wait_ready()
        if selected == CDCSTOP:
            p.start()
        p.cd(CDCSTOP)
        p.empty()
        if selected == CDCSTART:
            p.end_of_read()
            p.start()
            p.cd(CDCSTART)
            p.restart_frame(True)
            p.restart_frame(False)
            p.cd(CDCSTOP)
        p.end_of_read()
        return p.finish(guarded_backup=False)
    p.read_header(16, preroll=True)
    if selected == CDCTRN:
        p.start()
        p.emit(0x41F9, DATA >> 16, DATA + 2048, 0x3A3C, 143, 0x30FC, 0xA5A5, 0x51CD, 0xFFFA)
    p.transfer(16)
    if selected == CDCTRN:
        p.tail()
    if selected == CDCACK:
        p.start()
        p.observe_header(0x1601)
        p.cd(CDCSTOP)
        p.end_of_read()
        p.write(SCRATCH, (16).to_bytes(4, 'big'))
        p.cd(ROMREAD, a0=SCRATCH)
        p.read_header(16, preroll=True)
        p.transfer(16)
    p.cd(CDCACK)
    if selected == CDCACK:
        p.observe_header(0x1701)
    else:
        p.read_header(17)
    p.transfer(17)
    p.cd(CDCACK)
    p.cd(CDCSTOP)
    return p.finish(guarded_backup=False)


if __name__ == '__main__':
    selectors = (('CDCSTART', CDCSTART), ('CDCSTOP', CDCSTOP), ('CDCSTAT', CDCSTAT),
                 ('CDCREAD', CDCREAD), ('CDCTRN', CDCTRN), ('CDCACK', CDCACK))
    raise SystemExit(media_main(__doc__, [(name, decoder_case(selector)) for name, selector in selectors], stage=stage_decoder))
