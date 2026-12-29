import unittest

from test_mode1_cd_calls import drive_command
from test_mode1_seek import seek_packet
from test_mode1_variants import exercise, transport


def standby(mode):
    set_time = (0x31C1, 0x7D40, 0x4E75) if mode == 'ok' else (0x4E75,)
    check = (0x5278, 0x7D42, 0x0C78, 4, 0x7D42, 0x6626, 0x0C78, 4500, 0x7D40, 0x661E,
             *drive_command(1), *drive_command(2), 0x023C, 0xFE, 0x4E75)
    return transport({
        (0x15, 0x0700): (0x4278, 0x7D42, *seek_packet(4, 15), 0x4E75),
        (0x80, 0x0800): check,
        (0x84, 0x0900): set_time,
    })


class StandbyProbe(unittest.TestCase):
    def test_standby_requires_timer(self):
        exercise(self, 'standby', standby, ('CDBPAUSE',), ('ok', 'inert'))
