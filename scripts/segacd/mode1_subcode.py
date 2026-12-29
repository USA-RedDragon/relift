"""Probe subcode with authored P–W planes (Mega-CD BIOS Manual §3-S, pp. 26–28).

Each audio track repeats a distinct Q packet naming its index start. The R–W
pack has a zero command and instruction; its final five symbols encode a unit
at the end of the data field followed by four parity symbols. This checks the
reader, not display of graphics or correction of damaged packets. Verify the
drive's ring independently before trusting the acquisition results.
"""

import binascii

from mode1_calls import OUTPUT, SCRATCH
from mode1_play import MSCPLAY
from mode1_rom import DataProgram
from mode1_toc import media_main, prepare

SCDINIT, SCDSTART, SCDSTOP, SCDSTAT, SCDREAD, SCDPQ, SCDPQL = range(0x8E, 0x95)
NAMES = ('SCDINIT', 'SCDSTART', 'SCDSTOP', 'SCDSTAT', 'SCDREAD', 'SCDPQ', 'SCDPQL')
WORK = 0x11000
RW = bytes(19) + bytes((1, 15, 54, 59, 3))
Q = {1: bytes.fromhex('41010100000000000200'), 2: bytes.fromhex('01020100000000000415'),
     3: bytes.fromhex('01030100000000000532')}


def planes(track):
    q = Q[track]
    crc = binascii.crc_hqx(q, 0) ^ 0xFFFF
    rw = bytes(sum(((symbol >> bit) & 1) << (7 - i) for i, symbol in enumerate(RW[at:at + 8]))
               for bit in range(5, -1, -1) for _ in range(4) for at in range(0, 24, 8))
    return bytes(12) + q + crc.to_bytes(2, 'big') + rw


def stage_subcode(project):
    prepare(project)
    (project / 'tracks.sub').write_bytes(planes(1) * 165 + planes(2) * 92 + planes(3) * 90)


class Reader(DataProgram):
    def play(self, track):
        self.store(SCRATCH, track)
        self.cd(MSCPLAY, a0=SCRATCH)
        for _ in range(6):
            self.wait_for_update()
        selected = self.selected
        self.selected, self.setup = False, MSCPLAY
        self.emit(0x3438, 0x8068, 0x43F8, 0x8100)
        for offset, expected in ((14, 0x4000 if track == 2 else 0x4040), (20, 0x0F36), (22, 0x3B43)):
            self.emit(0x3631, 0x2000 | offset)
            self.reg(3, expected)
        self.selected = selected

    def read(self, call, expected=None):
        length = 24 if call == SCDREAD else 12
        self.guards(OUTPUT, length)
        poison = bytes([0xA5]) * length
        self.write(OUTPUT, poison)
        self.cd(call, a0=OUTPUT, carry=expected is None)
        self.address(0, OUTPUT)
        self.guards(OUTPUT, length, verify=True)
        self.check_bytes(OUTPUT, poison if expected is None else expected)

    def init(self):
        self.guards(WORK, 0x750)
        self.emit(0x41F9, WORK >> 16, WORK, 0x363C, 0x03A7, 0x30FC, 0xA5A5, 0x51CB, 0xFFFA)
        self.cd(SCDINIT, a0=WORK)
        self.guards(WORK, 0x750, verify=True)

    def changed(self):
        self.emit(0x41F9, WORK >> 16, WORK, 0x363C, 0x03A7, 0x0C58, 0xA5A5, 0x56CB, 0xFFFA)
        self.branch_on_mismatch(0x6700)

    def drain(self):
        self.emit(0x3E3C, 0x007F)
        at = len(self.code)
        self.cd(SCDPQ, a0=OUTPUT)
        self.emit(0x6508, 0x51CF, 2 * (at - len(self.code) - 2))
        self.branch_on_mismatch(0x6000)


def subcode_case(selected):
    p = Reader()
    p.initialize()
    if selected == SCDINIT:
        p.start()
    p.init()
    if selected == SCDSTAT:
        p.start()
        p.cd(SCDSTAT)
        p.emit(0x4A81)
        p.branch_on_mismatch()
        p.emit(0x4840, 0x4A40)
        p.branch_on_mismatch()
    if selected == SCDSTART:
        p.start()
    if selected in (SCDREAD, SCDPQ, SCDPQL):
        p.start()
        p.read(selected)
    p.play(2)
    for mode in ((0, 1, 2, 3) if selected == SCDSTART else (3,)):
        if selected == SCDSTART and mode:
            p.cd(SCDSTOP)
            p.init()
        p.cd(SCDSTART, d1=mode)
        p.wait_for_update()
        if selected == SCDSTART:
            p.read(SCDREAD, RW if mode & 1 else None)
            p.read(SCDPQ, Q[2] + bytes(2) if mode & 2 else None)
    if selected == SCDINIT:
        p.changed()
        p.read(SCDPQ, Q[2] + bytes(2))
    if selected == SCDSTOP:
        p.read(SCDPQ, Q[2] + bytes(2))
        p.start()
        p.cd(SCDSTOP)
        p.drain()
        p.play(3)
        p.read(SCDPQ)
    if selected == SCDSTAT:
        for _ in range(8):
            p.wait_for_update()
        p.cd(SCDSTAT)
        p.emit(0x4A01)
        p.branch_on_mismatch(0x6700)
    if selected == SCDREAD:
        p.read(SCDREAD, RW)
    if selected in (SCDPQ, SCDPQL):
        p.read(selected, Q[2] + bytes(2))
    if selected == SCDPQL:
        p.play(3)
        p.read(SCDPQL, Q[3] + bytes(2))
    p.guards(WORK, 0x750, verify=True)
    return p.finish(guarded_backup=False)


if __name__ == '__main__':
    cases = [(name, subcode_case(index)) for index, name in enumerate(NAMES, SCDINIT)]
    raise SystemExit(media_main(__doc__, cases, stage=stage_subcode))
