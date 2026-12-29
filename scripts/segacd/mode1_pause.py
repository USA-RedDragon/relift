"""ROMPAUSEON/OFF (Mega-CD BIOS Manual §3-R, p. 19).

The authored data track carries its sector number in every byte. Verify an
active read before pausing, then check both CDD motion and the next two
sectors after resuming. A prepared sector alone does not prove a restart.
"""

from mode1_calls import PAD_MASKS, SCRATCH
from mode1_cd_calls import CDBCHK
from mode1_play import check_motion, stage_playback
from mode1_rom import CDCACK, ROMREAD, DataProgram
from mode1_toc import media_main

ROMPAUSEON, ROMPAUSEOFF = 8, 9


class Pause(DataProgram):
    def motion(self, state, interval):
        for sample in range(2):
            self.cd(CDBCHK, carry=False)
            for addr, expected in ((0x8038, state << 8), (0x803A, 0), (0x803C, 2)):
                self.emit(0x3438, addr)
                self.reg(2, expected)
            self.emit(0x3438, 0x8040, 0x0242, 0x0400)
            self.reg(2, 0x0400)
            self.emit(0x3438, 0x803E, 0x0C42, 0x0106)
            self.branch_on_mismatch(0x6500)
            self.emit(0x0C42, 0x0704)
            self.branch_on_mismatch(0x6200)
            if sample:
                self.status(0x6D20 | interval)
                self.emit(0xB444)
                self.branch_on_mismatch(0x6300 if state == 1 else 0x6600)
            else:
                self.emit(0x3802)
                self.status(0x6D10 | interval)
                self.wait_for_update()


def pause_case(selected):
    p = Pause()
    p.initialize()
    p.write(SCRATCH, (16).to_bytes(4, 'big'))
    p.cd(ROMREAD, a0=SCRATCH)
    for _ in range(6):
        p.wait_for_update()
    p.motion(1, 1)
    p.read_header(16, preroll=True)
    p.transfer(16)
    p.cd(CDCACK)
    if selected == ROMPAUSEON:
        p.start()
    p.cd(ROMPAUSEON, setup_tag=0xC8)
    p.wait_for_update()
    p.motion(4, 2)
    if selected == ROMPAUSEOFF:
        p.start()
        p.cd(ROMPAUSEOFF)
        p.wait_for_update()
        p.motion(1, 3)
        for lba in (17, 18):
            p.read_header(lba)
            p.transfer(lba)
            p.cd(CDCACK)
    return p.finish(guarded_backup=False)


def observe(reports, mask, verdict):
    motion = (True, False) if mask == PAD_MASKS[0] else (True, False, True)
    return check_motion(reports, verdict, motion)


if __name__ == '__main__':
    cases = [('ROMPAUSEON', pause_case(ROMPAUSEON)), ('ROMPAUSEOFF', pause_case(ROMPAUSEOFF))]
    raise SystemExit(media_main(__doc__, cases, stage=stage_playback, observe=observe))
