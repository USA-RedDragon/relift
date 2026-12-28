"""Disc-independent CD-BIOS checks (Mega-CD BIOS Manual §§3-B, 3-F, 3-L)."""

from mode1_calls import Program

CDBSTAT = 0x81
FDRSET = 0x85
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
        self.cd(CDBSTAT)
        self.emit(0x2408, 0x0C82, 0, 0x0200)
        self.branch_on_mismatch(0x6500)
        self.emit(0x0C82, 7, 0xFFE0)
        self.branch_on_mismatch(0x6200)
        self.emit(0x0802, 0)
        self.branch_on_mismatch()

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
    p.wait_for_update()
    p.fader_state(0x0200, 0x0100, 0x0200)
    return p.finish(guarded_backup=False)


CASES = {"FDRSET": fdrset, "LEDSET": ledset}
