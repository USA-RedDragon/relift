import unittest

from test_mode1_cd_calls import drive_command
from test_mode1_variants import exercise, play_at, transport


def pause(mode):
    ok = (0x023C, 0xFE, 0x4E75)
    header = (0x203C, 2, 1, 0x3238, 0x8024, 0xE149, 0x8041)
    transfer = (*header, 0x22C0, 0x3038, 0x8024, 0x5D40, 0x1200, 0xE149, 0x8200,
                0x303C, 1023, 0x30C1, 0x51C8, 0xFFFC, 0xD0FC, 0x0120, *ok)
    hold = (*drive_command(6), 0x4E75)
    resume = (*drive_command(7), 0x4E75)
    if mode == 'inert':
        hold = (0x0C78, 0x6200, 0x8022, 0x6602, 0x4E75, *hold)
        resume = (0x4E75,)
    if mode == 'stale':
        hold = (0x0C78, 0x6200, 0x8022, 0x6600, 34, *drive_command(1), 0x4E75, *hold)
        resume = (0x31FC, 0x16, 0x8024, *resume)
    return transport({
        (0x17, 0x0700): (0x0C90, 0, 16, 0x6702, 0x4E75, 0x31FC, 0x16, 0x8024, *play_at(2, 16), 0x4E75),
        (0x80, 0x0800): (*drive_command(2), *ok),
        (8, 0x0900): hold,
        (9, 0x0A00): resume,
        (0x8A, 0x0B00): ok,
        (0x8B, 0x0C00): (*header, *ok),
        (0x8C, 0x0D00): transfer,
        (0x8D, 0x0E00): (0x5278, 0x8024, 0x4E75),
    })


class PauseProbe(unittest.TestCase):
    def test_no_op_and_stale_sector(self):
        exercise(self, 'pause', pause, ('ROMPAUSEON', 'ROMPAUSEOFF'), ('ok', 'inert', 'stale'))
