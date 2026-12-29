import unittest

from test_mode1_cd_calls import authored_firmware, drive_command, inert_calls
from test_mode1_variants import exercise


def tray(mode):
    ok = (0x023C, 0xFE, 0x4E75)
    busy = (0x003C, 1, 0x4E75)
    segments = {0x5F1C: (0x4EF8, 0x0300)}
    if mode != 'ok':
        route = inert_calls((0, 1, 2, 3), matched=mode == 'matched')
        segments[0x5F1C] = route.pop(0x5F22)
        segments.update(route)
    clear = (0x4278, 0x7D40)
    return authored_firmware({
        (0x10, 0x0400): (0x31FC, 4, 0x8036, 0x4E75),
        (0x80, 0x0500): (*drive_command(0), *ok),
        (0, 0x0600): (*clear, 0x4E75),
        (1, 0x0700): (0x4A78, 0x7D40, 0x6722, *clear, *drive_command(13), 0x4E75),
        (2, 0x0800): (0x31FC, 1, 0x7D40, *ok),
        (3, 0x0900): (0x4A78, 0x7D40, 0x6706, *busy, *ok),
    }, segments=segments)


class TrayProbe(unittest.TestCase):
    def test_request_cancel_and_service(self):
        exercise(self, 'tray', tray, ('CBTINIT', 'CBTINT', 'CBTOPENDISC', 'CBTOPENSTAT'),
                 ('ok', 'inert', 'matched'))
