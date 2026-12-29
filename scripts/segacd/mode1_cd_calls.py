"""Disc-independent CD-BIOS checks (Mega-CD BIOS Manual §§3-B, 3-D, 3-F, 3-L)."""

from mode1_calls import Program

DRVOPEN = 0x0A
CDBCHK = 0x80
CDBSTAT = 0x81
CDD_OPEN = 5
FDRSET = 0x85
FDRCHG = 0x86
LEDSET = 0x95
CDBIOS = 0x5F22


class CdProgram(Program):
    def cd(self, selector, **args):
        self.call(selector, entry=CDBIOS, **args)

    def wait_for_update(self):
        self.emit(0x3A38, 0x800C)
        poll = (0x3C38, 0x800C, 0x9C45, 0x0246, 0x0FFF, 0x0C46, 0x0800)
        self.emit(*poll, 0x6500 | ((-2 * (len(poll) + 1)) & 0xFF))

    def status_block(self):
        self.cd(CDBSTAT, a0=0)
        self.emit(0x2408, 0x0C82, 0, 0x0200)
        self.branch_on_mismatch(0x6500)
        self.emit(0x0C82, 7, 0xFFE0)
        self.branch_on_mismatch(0x6200)
        self.emit(0x0802, 0)
        self.branch_on_mismatch()

    def drive_status(self, open_expected):
        self.emit(0x3438, 0x8038, 0x0242, 0x0F00, 0x0C42, CDD_OPEN << 8)
        self.branch_on_mismatch(0x6600 if open_expected else 0x6700)

    def status_reports_door(self, open_expected):
        self.status_block()
        self.emit(0x0C28, CDD_OPEN, 4)
        self.branch_on_mismatch(0x6600 if open_expected else 0x6700)
        self.drive_status(open_expected)

    def wait_for_drive(self):
        for _ in range(4):
            self.wait_for_update()

    def led_state(self, mode, pins):
        self.status_block()
        self.emit(0x0C28, mode, 3)
        self.branch_on_mismatch()
        self.emit(0x3438, 0x8000, 0x0242, 0x0300)
        self.reg(2, pins)

    def fader_state(self, master, minimum, maximum):
        self.status_block()
        self.emit(0x0C68, master, 24)
        self.branch_on_mismatch()
        self.emit(0x3428, 26, 0xE84A, 0x0C42, minimum)
        self.branch_on_mismatch(0x6500)
        self.emit(0x0C42, maximum)
        self.branch_on_mismatch(0x6200)


def ledset():
    p = CdProgram()
    p.start()
    for mode, pins in ((1, 0x0200), (2, 0x0300)):
        p.cd(LEDSET, d1=mode)
        p.wait_for_update()
        p.led_state(mode, pins)
    return p.finish(guarded_backup=False)


def fdrset():
    p = CdProgram()
    p.start()
    for value in (0x8200, 0x0100):
        p.cd(FDRSET, d1=value)
        p.wait_for_update()
    p.fader_state(0x0200, 0x0100, 0x0100)
    p.cd(FDRSET, d1=0x0300)
    p.wait_for_drive()
    p.fader_state(0x0200, 0x0200, 0x0200)
    return p.finish(guarded_backup=False)


def drvopen():
    p = CdProgram()
    p.cd(CDBSTAT, a0=0)
    p.drive_status(False)
    p.start()
    p.cd(DRVOPEN)
    p.wait_for_drive()
    p.cd(CDBSTAT, a0=0)
    p.drive_status(True)
    return p.finish(guarded_backup=False)


def cdbchk():
    p = CdProgram()
    p.start()
    p.drive_status(False)
    p.cd(CDBCHK, carry=False)
    p.cd(DRVOPEN)
    p.cd(CDBCHK, carry=True)
    p.wait_for_drive()
    p.cd(CDBCHK, carry=False)
    p.drive_status(True)
    return p.finish(guarded_backup=False)


def cdbstat():
    p = CdProgram()
    p.start()
    p.status_reports_door(False)
    p.cd(DRVOPEN)
    p.wait_for_drive()
    p.status_reports_door(True)
    return p.finish(guarded_backup=False)


def fdrchg():
    p = CdProgram()
    p.start()
    for value in (0x8400, 0x0100):
        p.cd(FDRSET, d1=value)
        p.wait_for_update()
    p.fader_state(0x0400, 0x0100, 0x0100)
    p.cd(FDRCHG, d1=0x02000020)
    p.wait_for_update()
    p.fader_state(0x0400, 0x0101, 0x01FF)
    p.wait_for_drive()
    p.fader_state(0x0400, 0x0200, 0x0200)
    p.cd(FDRCHG, d1=0x00800400)
    p.wait_for_update()
    p.fader_state(0x0400, 0x0080, 0x0080)
    return p.finish(guarded_backup=False)


CASES = {"DRVOPEN": drvopen, "CDBCHK": cdbchk, "CDBSTAT": cdbstat,
         "FDRSET": fdrset, "FDRCHG": fdrchg, "LEDSET": ledset}
