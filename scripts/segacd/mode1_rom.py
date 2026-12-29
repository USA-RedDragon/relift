"""Read authored data with the cartridge CD-BIOS (Mega-CD BIOS Manual §§3-R and 3-C).

Each byte of each of the 165 user sectors is its LBA. Check the whole user
area, not the following EDC and parity fields. The endpoint case treats the
manual's 'sector where read ends' as the last sector, not a sector count.
Allow the documented two-to-four-frame pre-read. The seek window includes
the drive model's three-frame preroll through the requested position.
"""

from mode1_calls import PAD_MASKS, SCRATCH, TIMED_OUT
from mode1_cd_calls import CDBCHK, CdProgram
from mode1_play import check_motion, hold_elsewhere, stage_playback, verify_seek
from mode1_toc import DRVINIT, media_main

ROMREAD, ROMSEEK, ROMREADN, ROMREADE = 0x17, 0x18, 0x20, 0x21
CDCSTART, CDCSTOP, CDCSTAT, CDCREAD, CDCTRN, CDCACK = 0x87, 0x89, 0x8A, 0x8B, 0x8C, 0x8D
DATA, HEADER = 0x11000, 0x12000


def sector_header(lba):
    return (0x0002, (lba // 10 << 12) | (lba % 10 << 8) | 1)


class DataProgram(CdProgram):
    def initialize(self):
        self.store(SCRATCH, 0x01FF)
        self.cd(DRVINIT, a0=SCRATCH)
        self.wait_for_drive()
        self.cd(CDBCHK, carry=False)

    def wait_ready(self):
        self.emit(0x3E3C, 0x7FFF)
        start = len(self.code)
        self.cd(CDCSTAT, entry_carry=True)
        self.emit(0x6408, 0x51CF, 2 * (start - len(self.code) - 2), 0x6000, 0)
        self.branches.append((len(self.code) - 1, TIMED_OUT))

    def read_header(self, lba, preroll=False):
        if preroll:
            self.emit(0x7C04)
        start = len(self.code)
        self.wait_ready()
        self.emit(0x31FC, 0x0300, 0x8004)
        self.cd(CDCREAD, carry=False)
        self.emit(0x0C80, *sector_header(lba))
        if preroll:
            self.emit(0x6700, 0)
            ready = len(self.code) - 1
            self.branch_on_mismatch(0x6200)
            self.emit(0x0C80, *sector_header(lba - 4))
            self.branch_on_mismatch(0x6500)
            self.cd(CDCACK)
            self.emit(0x51CE, 2 * (start - len(self.code) - 1))
            self.branch_on_mismatch(0x6000)
            self.code[ready] = 2 * (len(self.code) - ready)
        else:
            self.branch_on_mismatch()

    def transfer(self, lba):
        self.guards(DATA, 0x920)
        self.guards(HEADER, 4)
        self.store(DATA, 0xFFFF)
        self.store(HEADER, 0xFFFF)
        self.cd(CDCTRN, a0=DATA, a1=HEADER, carry=False)
        self.address(0, DATA + 0x920)
        self.address(1, HEADER + 4)
        self.guards(DATA, 0x920, verify=True)
        self.guards(HEADER, 4, verify=True)
        hi, lo = sector_header(lba)
        self.memory(HEADER, hi)
        self.memory(HEADER + 2, lo)
        self.emit(0x41F9, DATA >> 16, DATA, 0x3A3C, 1023, 0x3418, 0x0C42, lba * 0x101)
        self.branch_on_mismatch()
        self.emit(0x51CD, 0xFFF4)

    def end_of_read(self):
        for _ in range(2):
            self.wait_for_update()
            self.cd(CDCSTAT, carry=True)


def rom_case(selector):
    p = DataProgram()
    p.initialize()
    if selector == ROMSEEK:
        hold_elsewhere(p)
    params = (16).to_bytes(4)
    if selector in (ROMREADN, ROMREADE):
        params += (2 if selector == ROMREADN else 18).to_bytes(4)
    p.guards(SCRATCH, len(params))
    p.write(SCRATCH, params)
    p.start()
    p.cd(selector, a0=SCRATCH)
    if selector == ROMSEEK:
        verify_seek(p, 2, 0x0103, 0x0106)
    else:
        for lba in range(16, {ROMREAD: 20, ROMREADN: 18, ROMREADE: 19}[selector]):
            p.read_header(lba, preroll=lba == 16)
            p.transfer(lba)
            p.cd(CDCACK)
        if selector == ROMREAD:
            p.cd(CDCSTOP)
        p.end_of_read()
    p.guards(SCRATCH, len(params), verify=True)
    return p.finish(guarded_backup=False)


def observe_rom(reports, mask, verdict):
    if verdict == "stop: frame limit":
        return "not run: timeout waiting for data"
    if mask == PAD_MASKS[3]:
        return check_motion(reports, verdict, (False, False))
    return verdict


if __name__ == "__main__":
    names = (("ROMREAD", ROMREAD), ("ROMREADN", ROMREADN), ("ROMREADE", ROMREADE), ("ROMSEEK", ROMSEEK))
    cases = [(name, rom_case(selector)) for name, selector in names]
    raise SystemExit(media_main(__doc__, cases, stage=stage_playback, observe=observe_rom))
