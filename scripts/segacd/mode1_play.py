"""Probe CD audio transport on the authored second track (Mega-CD BIOS Manual §§3-M and 3-B).

Track 2 covers 00:04:15 through 00:05:31. Check its first partial second,
frames 15 through 74, so both absolute reports are in one second and the
frame comparison cannot wrap. One 2048-tick stopwatch interval spans four
or five 434-tick drive frames (runtime/guests/segacd/cdd.h). Six intervals
allow the short seek and leave room for two moving samples and a pause.
After STOP the model resets the position and rereads the TOC; allow the
first five frames beyond 00:02:00 instead of requiring one precise frame.
"""

from mode1_calls import PAD_MASKS, SCRATCH
from mode1_cd_calls import CDBCHK, CdProgram
from mode1_toc import DRVINIT, media_main, prepare

MSCPLAY = 0x11
MSCSEEKT = 0x16
MSCSTOP = 2
MSCPAUSEON = 3
MSCPAUSEOFF = 4
PAUSE_TAG = 0xC3


def stage_playback(project):
    prepare(project)
    path = project / "probe-cart.bin"
    image = bytearray(path.read_bytes())
    image[0x150:0x160] = b"RELIFT CDD PROBE"
    path.write_bytes(image)


def observe_samples(reports, mask, verdict):
    if mask == PAD_MASKS[0]:
        return check_motion(reports, verdict, (True, False))
    count = (1, 1, 2, 3)[PAD_MASKS.index(mask)]
    return check_motion(reports, verdict, (True, False, True)[:count])


def check_motion(reports, verdict, motion):
    if verdict == "stop: frame limit":
        return "not run: timeout during playback"
    if verdict != "pass":
        return verdict
    paths = list(reports.glob("segacd-cdd-samples-*"))
    if len(paths) != 1:
        return "not run: missing CDD samples"
    with paths[0].open("rb") as stream:
        data = stream.read(16)
    if len(data) != 15 or any(value > 1 for value in data):
        return "not run: invalid CDD samples"
    for index, moving in enumerate(motion):
        done, fresh, irq, advancing, held = data[5 * index:5 * index + 5]
        if not done:
            return "not run: incomplete CDD sample"
        if not fresh:
            return "not run: stale CDD packet"
        if not irq:
            return "not run: missing CDD interrupt"
        if (advancing, held) != ((0, 0) if moving == 'reverse' else (moving, not moving)):
            return "fail"
    return verdict


def verify_seek(p, second, low, high, interval=1):
    for _ in range(6):
        p.wait_for_update()
    for sample in range(2):
        if sample:
            p.status(0x6D10 | interval)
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
            p.status(0x6D20 | interval)
            p.emit(0xB444)
            p.branch_on_mismatch()
        else:
            p.emit(0x3802)


def hold_elsewhere(p):
    p.write(SCRATCH + 8, bytes((0, 3, 0x30, 0)))
    p.cd(MSCSEEKT, a0=SCRATCH + 8)
    verify_seek(p, 3, 0x0207, 0x0300, interval=2)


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
        interval = {MSCPLAY: 1, PAUSE_TAG: 2, MSCPAUSEOFF: 3}[cause]
        self.status(0x6D10 | interval)
        self.wait_for_update()
        self.sample(state, cause)
        self.status(0x6D20 | interval)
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
        hold_elsewhere(p)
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
        for addr, expected in ((0x8038, 0x0400), (0x803A, 0), (0x803C, 2)):
            p.emit(0x3438, addr)
            p.reg(2, expected)
        p.emit(0x3438, 0x803E, 0x0C42, 0x0005)
        p.branch_on_mismatch(0x6200)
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
    cases = [(name, play_case(selector)) for name, selector in names]
    raise SystemExit(media_main(__doc__, cases, stage=stage_playback, observe=observe_samples))
