"""Disc-independent CD-BIOS checks (Mega-CD BIOS Manual §3-B and §3-L)."""

from mode1_calls import Program

CDBSTAT = 0x81
LEDSET = 0x95
CDBIOS = 0x5F22


class CdProgram(Program):
    def cd(self, selector, **args):
        self.call(selector, entry=CDBIOS, **args)

    def wait_for_update(self):
        self.emit(0x3A38, 0x800C)
        poll = (0x3C38, 0x800C, 0x9C45, 0x0246, 0x0FFF, 0x0C46, 0x0800)
        self.emit(*poll, 0x6500 | ((-2 * (len(poll) + 1)) & 0xFF))

    def led_state(self, mode, pins):
        self.cd(CDBSTAT)
        self.emit(0x2408, 0x0C82, 0, 0x0200)
        self.branch_on_mismatch(0x6500)
        self.emit(0x0C82, 7, 0xFFE0)
        self.branch_on_mismatch(0x6200)
        self.emit(0x0802, 0)
        self.branch_on_mismatch()
        self.emit(0x0C28, mode, 3)
        self.branch_on_mismatch()
        self.emit(0x3438, 0x8000, 0x0242, 0x0300)
        self.reg(2, pins)


def ledset():
    p = CdProgram()
    p.start()
    for mode, pins in ((1, 0x0200), (2, 0x0300)):
        p.cd(LEDSET, d1=mode)
        p.wait_for_update()
        p.led_state(mode, pins)
    return p.finish(guarded_backup=False)


CASES = {"LEDSET": ledset}
