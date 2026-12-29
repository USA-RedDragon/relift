"""CDBPAUSE differential timeout (Mega-CD BIOS Manual §3-B, p. 22).

Exercise two normal release values on identical paused tracks. Each
stopwatch interval is 2048/434 drive ticks. Sample before and after 4500
ticks, well before 9000. In this model STOP reloads the TOC and holds at
the start of track one. That is command evidence, not physical motor timing.
"""

from mode1_calls import SCRATCH
from mode1_cd_calls import CDBCHK
from mode1_play import check_motion, stage_playback, verify_seek
from mode1_seek import MSCSEEK
from mode1_toc import media_main
from mode1_variants import Track

CDBPAUSE = 0x84


def still_paused(p):
    p.cd(CDBCHK, carry=False)
    for address, expected in ((0x8038, 0x0400), (0x803A, 0), (0x803C, 4)):
        p.emit(0x3438, address)
        p.reg(2, expected)
    p.emit(0x3438, 0x803E, 0xB444)
    p.branch_on_mismatch()


def standby_case():
    p = Track()
    p.ready()
    p.store(SCRATCH, 2)
    p.start()
    for interval, ticks in enumerate((9000, 4500), 1):
        p.cd(CDBPAUSE, d1=ticks)
        p.cd(MSCSEEK, a0=SCRATCH)
        verify_seek(p, 4, 0x0102, 0x0105, interval)
        p.delay(920)
        still_paused(p)
        p.delay(55)
        p.cd(CDBCHK, carry=False)
        p.delay(5)
        if ticks == 9000:
            still_paused(p)
        else:
            verify_seek(p, 2, 0, 5, 3)
    return p.finish(guarded_backup=False)


def observe(reports, _mask, verdict):
    return check_motion(reports, verdict, (False, False, False))


if __name__ == '__main__':
    raise SystemExit(media_main(__doc__, [('CDBPAUSE', standby_case())],
                                stage=stage_playback, observe=observe, frames=8200))
