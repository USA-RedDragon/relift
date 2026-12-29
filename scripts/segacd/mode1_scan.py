"""Measure scan speed and both scan-off destinations (Mega-CD BIOS Manual §3-M, p. 17).

Extend track two to allow scanning on both sides of 00:12:15. Compare two
fresh absolute packets in sectors, not BCD, across four or five drive ticks.
The modeled scan advances 30 sectors per tick in either direction.
"""

from mode1_calls import PAD_MASKS, SCRATCH
from mode1_cd_calls import CDBCHK
from mode1_play import MSCPAUSEON, PAUSE_TAG, check_motion, stage_playback
from mode1_toc import media_main
from mode1_variants import MSCPLAYT, Track

MSCSCANFF, MSCSCANFR, MSCSCANOFF = 5, 6, 7


def stage_scan(project):
    stage_playback(project)
    with (project / 'left.raw').open('ab') as audio:
        audio.truncate(2352 * 1800)


class Scanner(Track):
    def digits(self, address):
        self.emit(0x3438, address, 0x3602, 0x0243, 15, 0xE04A, 0xC4FC, 10, 0xD443)

    def sector(self, state):
        self.cd(CDBCHK, carry=False)
        self.emit(0x3438, 0x8038)
        self.reg(2, state << 8)
        self.emit(0x3438, 0x803A)
        self.reg(2, 0)
        self.digits(0x803C)
        self.emit(0xC4FC, 75, 0x3E02)
        self.digits(0x803E)
        self.emit(0xD447)

    def rate(self, interval, state, low, high, reverse=False):
        self.sector(state)
        self.emit(0x3802)
        self.status(0x6D10 | interval)
        self.wait_for_update()
        self.sector(state)
        self.status(0x6D20 | interval)
        self.emit(0x9444)
        if reverse:
            self.emit(0x4442)
        self.emit(0x0C42, low)
        self.branch_on_mismatch(0x6500)
        self.emit(0x0C42, high)
        self.branch_on_mismatch(0x6200)


def scan_case(selector, paused=False):
    p = Scanner()
    p.ready()
    p.write(SCRATCH, bytes((0, 0x12, 0x15, 0)))
    p.cd(MSCPLAYT, a0=SCRATCH)
    p.delay(6)
    p.position(1, 0x0102, 0x0105, 0x0505)
    if paused:
        p.cd(MSCPAUSEON, setup_tag=PAUSE_TAG)
        p.wait_for_update()
        p.rate(1, 4, 0, 0)
    else:
        p.rate(1, 1, 4, 5)
    if selector != MSCSCANOFF:
        p.start()
    reverse = selector == MSCSCANFR
    p.cd(MSCSCANFR if reverse else MSCSCANFF, setup_tag=0xC5)
    p.wait_for_update()
    p.rate(2, 3, 120, 150, reverse)
    if selector == MSCSCANOFF:
        p.start()
        p.cd(MSCSCANOFF)
        p.wait_for_update()
        if paused:
            p.rate(3, 4, 0, 0)
        else:
            p.rate(3, 1, 4, 5)
    return p.finish(guarded_backup=False)


def observe(reports, mask, verdict):
    samples = ((True, True), (True, 'reverse'), (True, True, True), (False, True, False))
    return check_motion(reports, verdict, samples[PAD_MASKS.index(mask)])


if __name__ == '__main__':
    cases = [('MSCSCANFF', scan_case(MSCSCANFF)), ('MSCSCANFR', scan_case(MSCSCANFR)),
             ('MSCSCANOFF/play', scan_case(MSCSCANOFF)), ('MSCSCANOFF/pause', scan_case(MSCSCANOFF, True))]
    raise SystemExit(media_main(__doc__, cases, stage=stage_scan, observe=observe))
