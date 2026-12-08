#!/usr/bin/env python3
"""objrec.py: reads RELIFT_OBJECT_MOTION_RECORDS files (nvn_objmotion.c rec_write).

  objrec.py <rec-N.bin>                      lists the frame's captured draws and their pairs
  objrec.py <rec-N.bin> <draw> [w h [y_up]]  one draw: its banks, its records and those of its pair in rec-(N-1).bin,
                                             and the pixel motion per vertex (objmotion.frag's math)
"""
import os
import struct
import sys

import numpy as np

SLOTS = 14


def read(path):
    b = open(path, 'rb').read()
    magic, ver, gen, n, paired = struct.unpack_from('<IIQII', b, 0)
    assert magic == 0x43524D4F and ver == 1, 'not an object motion records file'
    o = 24
    draws = []
    for _ in range(n):
        vbuf, ibuf, prog, depth = struct.unpack_from('<4Q', b, o)
        o += 32
        count, first, base, cap, indexed, before, recs = struct.unpack_from('<7i', b, o)
        o += 28
        lens = struct.unpack_from('<%dH' % SLOTS, b, o)
        o += 2 * SLOTS
        banks = {}
        for s, ln in enumerate(lens):
            if ln:
                banks[s] = b[o:o + ln]
                o += ln
        rec = np.frombuffer(b, '<f4', 4 * recs, o).reshape(recs, 4).astype(np.float64)
        o += 16 * recs
        draws.append(dict(vbuf=vbuf, ibuf=ibuf, program=prog, depth=depth, count=count, first=first, base=base,
                          capacity=cap, indexed=indexed, before=before & 0xFFFFFFFF, banks=banks, rec=rec))
    return dict(gen=gen, paired=paired, draws=draws)


def pixels(now, then, w, h, y_up):
    ok = (now[:, 3] > 1e-6) & (then[:, 3] > 1e-6)
    d = (then[:, :2] / then[:, 3:4] - now[:, :2] / now[:, 3:4]) * 0.5 * np.array([w, h])
    if y_up:
        d[:, 1] = -d[:, 1]
    return d[ok]


def main():
    f = read(sys.argv[1])
    if len(sys.argv) == 2:
        print('frame', f['gen'], 'draws', len(f['draws']), 'pairing kept' if f['paired'] else 'no pairing kept')
        for i, d in enumerate(f['draws']):
            print('%3d vbuf %x ibuf %x prog %x count %d base %d cap %d before %s banks %s' % (
                i, d['vbuf'], d['ibuf'], d['program'], d['count'], d['base'] if d['indexed'] else d['first'],
                d['capacity'], d['before'] if d['before'] != 0xFFFFFFFF else '-',
                ','.join('%d:%d' % (s, len(v)) for s, v in d['banks'].items())))
        return
    i = int(sys.argv[2])
    w, h = (int(sys.argv[3]), int(sys.argv[4])) if len(sys.argv) > 4 else (1, 1)
    y_up = len(sys.argv) > 5 and sys.argv[5] == '1'
    d = f['draws'][i]
    prev = os.path.join(os.path.dirname(sys.argv[1]), 'rec-%06d.bin' % (f['gen'] - 1))
    np.set_printoptions(precision=4, suppress=True, linewidth=160)
    print('frame', f['gen'], 'draw', i, 'before', d['before'])
    if d['before'] == 0xFFFFFFFF or not os.path.exists(prev):
        return
    e = read(prev)['draws'][d['before']]
    for k in ('vbuf', 'ibuf', 'program', 'count', 'capacity'):
        print(k, d[k], e[k])
    for s in sorted(set(d['banks']) | set(e['banks'])):
        a, b = d['banks'].get(s, b''), e['banks'].get(s, b'')
        rows = [r for r in range(min(len(a), len(b)) // 16) if a[16 * r:16 * r + 16] != b[16 * r:16 * r + 16]]
        print('bank', s, 'bytes', len(a), len(b), 'changed rows', rows[:32])
    n = min(len(d['rec']), len(e['rec']))
    m = pixels(d['rec'][:n], e['rec'][:n], w, h, y_up)
    print('records', n, 'motion px: mean', m.mean(0) if len(m) else None, 'min', m.min(0) if len(m) else None,
          'max', m.max(0) if len(m) else None)
    print('first records now\n', d['rec'][:4], '\nthen\n', e['rec'][:4])


if __name__ == '__main__':
    main()
