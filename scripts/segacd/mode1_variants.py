"""One-shot, repeat, timed and paused playback (Mega-CD BIOS Manual §3-M, pp. 14–15).

Track two ends at 00:05:32. Check the start, a point late in the same track,
then either a held boundary or renewed progress near the start. Continuous
play would be well into track three. The timed start is inside track three.
"""

from mode1_calls import PAD_MASKS, SCRATCH
from mode1_cd_calls import CDBCHK
from mode1_play import MSCPAUSEOFF, Playback, check_motion, hold_elsewhere, stage_playback, verify_seek
from mode1_toc import DRVINIT, media_main

MSCPLAY1, MSCPLAYR, MSCPLAYT, MSCSEEK1 = 0x12, 0x13, 0x14, 0x19


class Track(Playback):
    def delay(self, intervals):
        self.emit(0x3E3C, intervals - 1)
        start = len(self.code)
        self.wait_for_update()
        self.emit(0x51CF, 2 * (start - len(self.code) - 1))

    def position(self, state, second, low, high):
        self.cd(CDBCHK, carry=False)
        for addr, value in ((0x8038, state << 8), (0x803A, 0), (0x803C, second)):
            self.emit(0x3438, addr)
            self.reg(2, value)
        self.emit(0x3438, 0x8040, 0x0242, 0x0400)
        self.reg(2, 0)
        self.emit(0x3438, 0x803E, 0x0C42, low)
        self.branch_on_mismatch(0x6500)
        self.emit(0x0C42, high)
        self.branch_on_mismatch(0x6200)

    def pair(self, interval, state, second, low, high):
        self.position(state, second, low, high)
        self.emit(0x3802)
        self.status(0x6D10 | interval)
        self.wait_for_update()
        self.position(state, second, low, high)
        self.status(0x6D20 | interval)
        self.emit(0xB444)
        self.branch_on_mismatch(0x6300 if state == 1 else 0x6600)

    def ready(self):
        self.store(SCRATCH, 0x01FF)
        self.cd(DRVINIT, a0=SCRATCH)
        self.wait_for_drive()
        self.cd(CDBCHK, carry=False)


def variant_case(selector):
    p = Track()
    p.ready()
    hold_elsewhere(p)
    argument = bytes((0, 5, 0x47, 0)) if selector == MSCPLAYT else bytes((0, 2))
    p.guards(SCRATCH, len(argument))
    p.write(SCRATCH, argument)
    p.start()
    p.cd(selector, a0=SCRATCH)
    paused = selector == MSCSEEK1
    if paused:
        verify_seek(p, 4, 0x0102, 0x0105, interval=2)
        p.cd(MSCPAUSEOFF)
    p.delay(6)
    if selector == MSCPLAYT:
        p.pair(1, 1, 5, 0x0500, 0x0704)
    else:
        p.pair(1, 1, 4, 0x0105, 0x0505)
        p.delay(9 if paused else 11)
        p.position(1, 5, 0, 0x0205)
        p.delay(4)
        p.cd(CDBCHK, carry=False)
        p.delay(6)
        if selector == MSCPLAYR:
            p.pair(3, 1, 4, 0x0105, 0x0600)
        else:
            p.pair(3, 4, 5, 0x0207, 0x0307)
    p.guards(SCRATCH, len(argument), verify=True)
    p.check_bytes(SCRATCH, argument)
    return p.finish(guarded_backup=False)


def observe(reports, mask, verdict):
    samples = ((True, False, False), (True, False, True), (True, False), (True, False, False))
    return check_motion(reports, verdict, samples[PAD_MASKS.index(mask)])


if __name__ == '__main__':
    names = (('MSCPLAY1', MSCPLAY1), ('MSCPLAYR', MSCPLAYR), ('MSCPLAYT', MSCPLAYT), ('MSCSEEK1', MSCSEEK1))
    raise SystemExit(media_main(__doc__, [(name, variant_case(s)) for name, s in names],
                                stage=stage_playback, observe=observe))
