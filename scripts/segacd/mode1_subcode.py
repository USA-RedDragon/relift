"""Probe subcode with authored P–W planes (Mega-CD BIOS Manual §3-S, pp. 26–28).

Each audio track repeats a distinct Q packet naming its index start. The R–W
pack has a zero command and instruction; its final five symbols encode a unit
at the end of the data field followed by four parity symbols. This checks the
reader, not display of graphics or correction of damaged packets. Verify the
drive's ring independently before trusting the acquisition results. Track 4
flips only the last Q CRC bit. Track 5 damages three symbols in every pack.
The full queue case leaves more than 0x750 bytes of packs unread (twelve
waits of at least four frames, four packs of 24 bytes per frame). For a
successful read, distinguish the manual's original buffer from the next
buffer described by the community header. Empty reads transfer no bytes.
"""

import binascii

from mode1_calls import OUTPUT, PAD_MASKS, REPORT_AT, SCRATCH
from mode1_play import MSCPLAY
from mode1_rom import DataProgram
from mode1_toc import media_main, prepare

SCDINIT, SCDSTART, SCDSTOP, SCDSTAT, SCDREAD, SCDPQ, SCDPQL = range(0x8E, 0x95)
NAMES = ('SCDINIT', 'SCDSTART', 'SCDSTOP', 'SCDSTAT', 'SCDREAD', 'SCDPQ', 'SCDPQL', 'SCDSTAT-Q', 'SCDSTAT-RW')
BAD_Q, BAD_RW = 0x95, 0x96
WORK = 0x11000
RW = bytes(19) + bytes((1, 15, 54, 59, 3))
Q = {1: bytes.fromhex('41010100000000000200'), 2: bytes.fromhex('01020100000000000415'),
     3: bytes.fromhex('01030100000000000532'), 4: bytes.fromhex('01040100000000000647'),
     5: bytes.fromhex('01050100000000000762')}


def planes(track):
    q = Q[track]
    crc = binascii.crc_hqx(q, 0) ^ 0xFFFF ^ int(track == 4)
    pack = bytes((21, 42, 48)) + RW[3:] if track == 5 else RW
    rw = bytes(sum(((symbol >> bit) & 1) << (7 - i) for i, symbol in enumerate(pack[at:at + 8]))
               for bit in range(5, -1, -1) for _ in range(4) for at in range(0, 24, 8))
    return bytes(12) + q + crc.to_bytes(2, 'big') + rw


def stage_subcode(project):
    prepare(project)
    with (project / 'tracks.cue').open('a', encoding='ascii') as cue:
        for number in (4, 5):
            name = f'error{number}.raw'
            (project / name).write_bytes(bytes(2352 * 90))
            cue.write(f'FILE "{name}" BINARY\n TRACK 0{number} AUDIO\n INDEX 01 00:00:00\n')
    records = (planes(i) * count for i, count in enumerate((165, 92, 90, 90, 90), 1))
    (project / 'tracks.sub').write_bytes(b''.join(records))


class Reader(DataProgram):
    def cd(self, selector, **args):
        if SCDINIT <= selector <= SCDPQL:
            args.setdefault('d1', 0)
            args.setdefault('entry_carry', False)
            self.emit(0x7000)
        super().cd(selector, **args)

    def counters(self, damaged=None, full=False):
        self.emit(0x7000 if damaged else 0x70FF)
        super().cd(SCDSTAT, d1=0 if full else 0xFFFFFFFF, entry_carry=False)
        self.emit(0x4840, 0x3400, 0x0242, 0xFF00)
        self.branch_on_mismatch(0x6700 if damaged == BAD_Q else 0x6600)
        self.emit(0x4A00)
        self.branch_on_mismatch(0x6700 if damaged == BAD_RW else 0x6600)
        if full:
            self.emit(0x2401, 0x0282, 0xFFFF, 0xFF00)
            self.branch_on_mismatch()
            self.emit(0x4A01)
            self.branch_on_mismatch(0x6700)
        else:
            self.emit(0x4A81)
            self.branch_on_mismatch()

    def play(self, track):
        self.store(SCRATCH, track)
        self.cd(MSCPLAY, a0=SCRATCH)
        for _ in range(6):
            self.wait_for_update()
        selected = self.selected
        self.selected, self.setup = False, MSCPLAY
        self.emit(0x3438, 0x8068, 0x43F8, 0x8100)
        source = planes(track)
        for offset in (0, 2, 12, 14, 20, 22, 94):
            expected = int.from_bytes(bytes(sum(((source[channel * 12 + i // 8] >> (7 - i % 8)) & 1) << (7 - channel)
                                                for channel in range(8)) for i in (offset, offset + 1)), 'big')
            self.emit(0x3631, 0x2000 | offset)
            self.reg(3, expected)
        self.selected = selected

    def read(self, call, expected=None):
        length = 24 if call == SCDREAD else 12
        self.guards(OUTPUT, length)
        poison = bytes([0xA5]) * length
        self.write(OUTPUT, poison)
        self.cd(call, a0=OUTPUT, carry=expected is None)
        if expected is None:
            self.address(0, OUTPUT)
        else:
            self.emit(0x2408, 0x0C82, OUTPUT >> 16, OUTPUT, 0x670E, 0x0C82, OUTPUT >> 16, OUTPUT + length)
            self.branch_on_mismatch()
            self.emit(0x7602, 0x6002, 0x7601, 0x31C3, 0x8026)
        self.guards(OUTPUT, length, verify=True)
        self.check_bytes(OUTPUT, poison if expected is None else expected)

    def init(self, work=WORK):
        self.guards(work, 0x750)
        self.emit(0x41F9, work >> 16, work, 0x363C, 0x03A7, 0x30FC, 0xA5A5, 0x51CB, 0xFFFA)
        self.cd(SCDINIT, a0=work)
        self.guards(work, 0x750, verify=True)

    def changed(self):
        self.emit(0x41F9, WORK >> 16, WORK, 0x363C, 0x03A7, 0x0C58, 0xA5A5, 0x56CB, 0xFFFA)
        self.branch_on_mismatch(0x6700)

    def drain(self, call):
        self.emit(0x3E3C, 0x007F)
        at = len(self.code)
        self.cd(call, a0=OUTPUT)
        self.emit(0x6508, 0x51CF, 2 * (at - len(self.code) - 2))
        self.branch_on_mismatch(0x6000)


def subcode_case(selected):
    p = Reader()
    p.initialize()
    if selected == SCDINIT:
        p.init(WORK + 0x800)
        p.start()
    p.init()
    if selected in (SCDSTAT, BAD_Q, BAD_RW):
        p.start()
        p.counters()
    if selected == SCDSTART:
        p.start()
    if selected in (SCDREAD, SCDPQ, SCDPQL):
        p.start()
        p.read(selected)
    p.play({BAD_Q: 4, BAD_RW: 5}.get(selected, 2))
    for mode in ((1, 2, 3, 0) if selected == SCDSTART else (3,)):
        if selected == SCDSTART and mode in (2, 3):
            p.cd(SCDSTOP)
            p.init()
        p.cd(SCDSTART, d1=mode)
        if mode == 0:
            p.drain(SCDREAD)
            p.drain(SCDPQ)
            p.play(3)
        if selected == SCDSTAT:
            p.counters()
        p.wait_for_update()
        if selected == SCDSTART:
            p.read(SCDREAD, RW if mode & 1 else None)
            p.read(SCDPQ, Q[2] + bytes(2) if mode & 2 else None)
    if selected == SCDINIT:
        p.guards(WORK + 0x800, 0x750, verify=True)
        p.changed()
        p.read(SCDPQ, Q[2] + bytes(2))
    if selected == SCDSTOP:
        p.read(SCDPQ, Q[2] + bytes(2))
        p.read(SCDREAD, RW)
        p.start()
        p.cd(SCDSTOP)
        p.drain(SCDPQ)
        p.drain(SCDREAD)
        p.play(3)
        p.read(SCDPQ)
        p.read(SCDREAD)
    if selected in (BAD_Q, BAD_RW):
        p.wait_for_update()
        p.counters(damaged=selected)
    if selected == SCDSTAT:
        for _ in range(12):
            p.wait_for_update()
        p.counters(full=True)
    if selected == SCDREAD:
        p.read(SCDREAD, RW)
    if selected in (SCDPQ, SCDPQL):
        p.read(selected, Q[2] + bytes(2))
    if selected == SCDPQL:
        p.emit(0x31F8, 0x8026, 0x802C)
        p.play(3)
        p.read(SCDPQL, Q[3] + bytes(2))
    p.guards(WORK, 0x750, verify=True)
    return p.finish(guarded_backup=False)


def observe_reader(reports, mask, verdict):
    if verdict != 'pass' or NAMES[PAD_MASKS.index(mask)] not in ('SCDREAD', 'SCDPQ', 'SCDPQL'):
        return verdict
    with (reports.parent / 'ram.bin').open('rb') as stream:
        stream.seek(REPORT_AT + 6)
        marker = int.from_bytes(stream.read(2), 'big')
        if NAMES[PAD_MASKS.index(mask)] == 'SCDPQL':
            stream.seek(REPORT_AT + 12)
            first = int.from_bytes(stream.read(2), 'big')
            if first != marker:
                return {(1, 2): 'fail; A0 unchanged then advanced',
                        (2, 1): 'fail; A0 advanced then unchanged'}.get((first, marker), 'not run: report missing')
    return {1: 'pass; A0 unchanged', 2: 'pass; A0 advanced'}.get(marker, 'not run: report missing')


if __name__ == '__main__':
    cases = [(name, subcode_case(index)) for index, name in enumerate(NAMES, SCDINIT)]
    raise SystemExit(media_main(__doc__, cases, stage=stage_subcode, observe=observe_reader))
