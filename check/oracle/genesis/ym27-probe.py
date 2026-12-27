import argparse
import csv
import sys


def trace(mode, manual, status_enable, operator, phase, tl_offset):
    rows = [(0, 'reset', '0', '', 'assert reset'), (1152, 'reset', '1', '', 'release reset')]
    t = 1728

    def write(reg, value, at, cue=''):
        rows.extend([(at, 'write', '0', f'{reg:02x}', ''),
                     (at + 24, 'write', '1', f'{value:02x}', cue)])

    registers = [(0xb2, 7), (0xb6, 0xc0)]
    for op, offset in enumerate((0, 8, 4, 12)):
        registers.extend([(0x32 + offset, 1), (0x42 + offset, 0x10 if op == operator else 0x7f),
                          (0x52 + offset, 0x1f if op == operator else 0), (0x62 + offset, 0),
                          (0x72 + offset, 0), (0x82 + offset, 0xff)])
    registers.extend([(0xa6, 0x2a), (0xa2, 0x91)])
    for high, low in ((0xad, 0xa9), (0xae, 0xaa), (0xac, 0xa8)):
        registers.extend([(high, 0x2a), (low, 0x91)])
    registers.extend([(0x24, 0xfa), (0x25, 0), (0x27, mode << 6),
                      (0x28, (0x10 << operator) | 2 if manual else 2)])
    for reg, val in registers:
        write(reg, val, t)
        t += 432

    load = ((t + 143) // 144) * 144 + phase
    control = (mode << 6) | (4 if status_enable else 0)
    write(0x27, control | 1, load, 'initial load edge')
    write(0x42 + (0, 8, 4, 12)[operator], 0x20, load + tl_offset, 'TL change')
    write(0x27, control | 1, load + 2304, 'repeat LOAD=1')
    write(0x27, control | 0x11, load + 4608, 'clear status without changing LOAD')
    write(0x27, control | 0x10, load + 8064, 'stop and clear')
    write(0x27, control | 1, load + 8928, 'reload rising edge')
    occupied = [clock for clock, event, _, _, _ in rows if event == 'write']
    for clock in range(load - 36, load + 12960, 12):
        if all(abs(clock - w) >= 12 for w in occupied):
            rows.append((clock, 'read', '0', '', 'sample timer status'))
    return sorted(rows)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--mode', type=int, choices=range(4), default=2)
    parser.add_argument('--manual', action='store_true')
    parser.add_argument('--status-disabled', action='store_true')
    parser.add_argument('--operator', type=int, choices=range(4), default=0)
    parser.add_argument('--phase', type=int, choices=range(144), default=0)
    parser.add_argument('--tl-offset', type=int, default=1440)
    args = parser.parse_args()
    if not 1008 <= args.tl_offset <= 1728 and not 2880 <= args.tl_offset <= 4032:
        parser.error('--tl-offset must be in 1008..1728 or 2880..4032')
    writer = csv.writer(sys.stdout, lineterminator='\n')
    writer.writerow(['ym_input_clock', 'event', 'port', 'data_hex', 'cue'])
    writer.writerows(trace(args.mode, args.manual, not args.status_disabled, args.operator, args.phase, args.tl_offset))


if __name__ == '__main__':
    main()
