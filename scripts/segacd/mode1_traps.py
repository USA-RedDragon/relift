"""Sub TRAP #0–15 via the writable targets (Mega-CD BIOS Manual §5-4).

Use the documented exception table locations from Megadev lib/sub/memmap.def.h.
The processor vector itself is never patched. Each reset selects one case;
two distinct trap sites must deliver a fresh six-byte 68000 exception frame
and return through RTE with the original supervisor stack and flags.
"""

import argparse
from pathlib import Path
import shutil

from mode1_calls import Program, run_group
from mode1_probe import words


def install(project):
    path = project / 'probe-sub.bin'
    module = bytearray(path.read_bytes())
    if len(module) > 0x3000:
        raise ValueError('trap callers overlap handlers')
    module.extend(bytes(0x3200 - len(module)))
    for n in range(16):
        handler = words(0x4E71, 0x4E71, 0x3217, 0x242F, 2, 0x5245, 0x3C3C, 0x7100 + n, 0x4E73)
        offset = 0x3000 + n * 32
        module[offset:offset + len(handler)] = handler
    module[20:24] = len(module).to_bytes(4, 'big')
    path.write_bytes(module)


def trap_case(n):
    p = Program()
    slot = 0x5FA0 + 6 * n
    target = 0x9000 + 32 * n
    p.emit(0x46FC, 0x2700)
    p.memory(4 * (32 + n), 0)
    p.memory(4 * (32 + n) + 2, slot)
    p.start()
    p.write(slot, words(0x4EF9, 0, target))
    p.check_bytes(slot, words(0x4EF9, 0, target))
    p.emit(0x280F, 0x7A00, 0x72FF, 0x74FF)
    for count, sr in enumerate((0x2715, 0x270A), 1):
        p.emit(0x7CFF, 0x43FA, 8, 0x46FC, sr, 0x4E40 | n, 0x40C0)
        p.reg(0, sr)
        p.reg(1, sr)
        p.emit(0xB489)
        p.branch_on_mismatch()
        p.emit(0xB88F)
        p.branch_on_mismatch()
        p.reg(5, count)
        p.reg(6, 0x7100 + n)
    return p.finish(guarded_backup=False)


def trap_cases(first):
    return [(f'EXVEC_TRAP{n:X}', trap_case(n)) for n in range(first, first + 8)]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('bios', nargs='*', type=Path)
    parser.add_argument('--relift', default='relift')
    parser.add_argument('--timeout', type=int, default=580)
    args = parser.parse_args()
    if args.timeout <= 0:
        return 2
    cli = shutil.which(args.relift)
    results = [run_group(trap_cases(first), args.bios or [None], str(Path(cli).resolve()) if cli else None,
                         args.timeout, install) for first in (0, 8)]
    return 1 if 1 in results else max(results)


if __name__ == '__main__':
    raise SystemExit(main())
