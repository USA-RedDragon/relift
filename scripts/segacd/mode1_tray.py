"""Cartridge tray requests (Mega-CD BIOS Manual §6-1, pp. 36–37).

Require a pending request before periodic service. Prove that cancellation
prevents the transition, then open the same tray for real. The stopwatch
runs at about 32.55 kHz: 542 ticks give the documented 16.6 ms cadence.
No boot data is submitted or executed.
"""

from mode1_cd_calls import CDBCHK
from mode1_toc import media_main
from mode1_variants import Track

CBTINIT, CBTINT, CBTOPENDISC, CBTOPENSTAT = range(4)


class Tray(Track):
    def boot(self, call, carry=None):
        self.call(call, entry=0x5F1C, setup_tag=0xD0 + call, carry=carry)

    def closed(self):
        self.cd(CDBCHK, carry=False)
        self.drive_status(False)

    def service(self):
        self.emit(0x3E3C, 11)
        start = len(self.code)
        self.emit(0x3A38, 0x800C, 0x3C38, 0x800C, 0x9C45, 0x0246, 0x0FFF, 0x0C46, 542, 0x65F0)
        self.boot(CBTINT)
        self.emit(0x51CF, 2 * (start - len(self.code) - 1))


def tray_case(selector):
    p = Tray()
    p.ready()
    p.boot(CBTINIT)
    p.closed()
    if selector == CBTINIT:
        p.boot(CBTOPENDISC, False)
        p.boot(CBTOPENSTAT, True)
        p.start()
        p.boot(CBTINIT)
        p.service()
        p.boot(CBTOPENSTAT, False)
        p.closed()
    if selector == CBTOPENDISC:
        p.start()
    p.boot(CBTOPENDISC, False)
    if selector == CBTOPENSTAT:
        p.start()
    p.boot(CBTOPENSTAT, True)
    p.wait_for_update()
    p.closed()
    p.boot(CBTOPENSTAT, True)
    if selector == CBTINT:
        p.start()
    p.service()
    p.boot(CBTOPENSTAT, False)
    p.cd(CDBCHK, carry=False)
    p.drive_status(True)
    return p.finish(guarded_backup=False)


if __name__ == '__main__':
    names = ('CBTINIT', 'CBTINT', 'CBTOPENDISC', 'CBTOPENSTAT')
    raise SystemExit(media_main(__doc__, [(name, tray_case(index)) for index, name in enumerate(names)]))
