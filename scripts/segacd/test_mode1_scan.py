import unittest

from test_mode1_cd_calls import drive_command
from test_mode1_variants import exercise, transport


def scanner(mode):
    def command(number):
        if mode == 'inert' and number in (8, 9):
            return (0x4E75,)
        return (*drive_command(number), 0x4E75)

    timed = (0x0300, 0, 0x0102, 0x0105, 3)
    play = tuple(word for index, pair in enumerate(timed) for word in (0x31FC, pair, 0x8042 + index * 2))
    refresh = drive_command(2)
    resume = (0x0C78, 0x6204, 0x8022, 0x6600, 34, *command(6), *command(7))
    if mode == 'inert':
        resume = (0x4E75,)
    return transport({
        (0x14, 0x0800): (0x0C90, 0x12, 0x1500, 0x6702, 0x4E75, *play, 0x4E75),
        (0x80, 0x0900): (*refresh, 0x023C, 0xFE, 0x4E75),
        (3, 0x0A00): command(6),
        (5, 0x0B00): command(8) if mode != 'inert' else (0x0C78, 0x6202, 0x8022, 0x6402, 0x4E75, *drive_command(8), 0x4E75),
        (6, 0x0C00): command(9),
        (7, 0x0D00): resume,
    })


class ScanProbe(unittest.TestCase):
    def test_direction_and_restore(self):
        exercise(self, 'scan', scanner, ('MSCSCANFF', 'MSCSCANFR', 'MSCSCANOFF/play', 'MSCSCANOFF/pause'),
                 ('ok', 'inert'))
