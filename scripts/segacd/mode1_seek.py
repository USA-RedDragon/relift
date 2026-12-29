"""Probe MSCSEEK and MSCSEEKT (Mega-CD BIOS Manual §3-M, pp. 15–16).

The CDD seek starts three frames before its target (cdd.c:seek). Allow that
preroll through the requested frame. Then require an unchanged position
across a fresh absolute packet and four or five drive ticks. The authored
second track starts at 00:04:15; 00:05:47 is inside the third track.
"""

from mode1_calls import SCRATCH
from mode1_cd_calls import CDBCHK, CdProgram
from mode1_play import check_motion, stage_playback
from mode1_toc import DRVINIT, media_main

MSCSEEK = 0x15
MSCSEEKT = 0x16


def verify_seek(p, second, low, high):
    for _ in range(6):
        p.wait_for_update()
    for sample in range(2):
        if sample:
            p.status(0x6D11)
            p.wait_for_update()
        p.cd(CDBCHK, carry=False)
        for addr, value in ((0x8038, 0x0400), (0x803A, 0), (0x803C, second)):
            p.emit(0x3438, addr)
            p.reg(2, value)
        p.emit(0x3438, 0x803E, 0x0C42, low)
        p.branch_on_mismatch(0x6500)
        p.emit(0x0C42, high)
        p.branch_on_mismatch(0x6200)
        if sample:
            p.status(0x6D21)
            p.emit(0xB444)
            p.branch_on_mismatch()
        else:
            p.emit(0x3802)


def seek_case(selector):
    p = CdProgram()
    p.store(SCRATCH, 0x01FF)
    p.cd(DRVINIT, a0=SCRATCH)
    p.wait_for_drive()
    p.cd(CDBCHK, carry=False)
    if selector == MSCSEEK:
        argument, second, low, high = bytes((0, 2)), 4, 0x0102, 0x0105
    else:
        argument, second, low, high = bytes((0, 5, 0x47, 0)), 5, 0x0404, 0x0407
    p.guards(SCRATCH, len(argument))
    p.write(SCRATCH, argument)
    p.start()
    p.cd(selector, a0=SCRATCH)
    verify_seek(p, second, low, high)
    p.guards(SCRATCH, len(argument), verify=True)
    return p.finish(guarded_backup=False)


def observe_seek(reports, _mask, verdict):
    return check_motion(reports, verdict, (False,))


if __name__ == "__main__":
    cases = [("MSCSEEK", seek_case(MSCSEEK)), ("MSCSEEKT", seek_case(MSCSEEKT))]
    raise SystemExit(media_main(__doc__, cases, stage=stage_playback, observe=observe_seek))
