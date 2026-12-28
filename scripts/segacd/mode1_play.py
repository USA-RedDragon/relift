"""Probe CD audio transport on the authored second track (Mega-CD BIOS Manual §§3-M and 3-B)."""

from mode1_calls import SCRATCH
from mode1_cd_calls import CDBCHK, CdProgram
from mode1_toc import DRVINIT, media_main

MSCPLAY = 0x11
MSCSTOP = 2
MSCPAUSEON = 3
MSCPAUSEOFF = 4
PAUSE_TAG = 0xC3


class Playback(CdProgram):
    def sample(self, state, cause):
        self.cd(CDBCHK, carry=False)
        self.setup = cause
        for addr, expected in ((0x8038, state << 8), (0x803A, 0), (0x803C, 4)):
            self.emit(0x3438, addr)
            self.reg(2, expected)
        self.emit(0x3438, 0x8040, 0x0242, 0x0400)
        self.reg(2, 0)
        self.emit(0x3438, 0x803E, 0x0C42, 0x0105)
        self.branch_on_mismatch(0x6500)
        self.emit(0x0C42, 0x0704)
        self.branch_on_mismatch(0x6200)

    def movement(self, state, cause):
        self.sample(state, cause)
        self.emit(0x3802)
        self.wait_for_update()
        self.sample(state, cause)
        self.emit(0xB444)
        self.branch_on_mismatch(0x6300 if state == 1 else 0x6600)


def play_case(selected):
    p = Playback()
    p.guards(SCRATCH, 2)
    p.store(SCRATCH, 0x01FF)
    p.cd(DRVINIT, a0=SCRATCH)
    p.wait_for_drive()
    p.cd(CDBCHK, carry=False)
    p.store(SCRATCH, 2)
    if selected == MSCPLAY:
        p.start()
    p.cd(MSCPLAY, a0=SCRATCH)
    for _ in range(6):
        p.wait_for_update()
    p.movement(1, MSCPLAY)
    p.guards(SCRATCH, 2, verify=True)
    if selected == MSCSTOP:
        p.start()
        p.cd(MSCSTOP)
        p.wait_for_update()
        p.cd(CDBCHK, carry=False)
        p.emit(0x3438, 0x8038, 0x0242, 0x0F00, 0x6708, 0x0C42, 0x0900)
        p.branch_on_mismatch()
    if selected in (MSCPAUSEON, MSCPAUSEOFF):
        if selected == MSCPAUSEON:
            p.start()
        p.cd(MSCPAUSEON, setup_tag=PAUSE_TAG)
        p.wait_for_update()
        p.movement(4, PAUSE_TAG)
    if selected == MSCPAUSEOFF:
        p.start()
        p.cd(MSCPAUSEOFF)
        p.wait_for_update()
        p.movement(1, MSCPAUSEOFF)
    return p.finish(guarded_backup=False)


if __name__ == "__main__":
    names = (("MSCPLAY", MSCPLAY), ("MSCSTOP", MSCSTOP), ("MSCPAUSEON", MSCPAUSEON), ("MSCPAUSEOFF", MSCPAUSEOFF))
    raise SystemExit(media_main(__doc__, [(name, play_case(selector)) for name, selector in names]))
