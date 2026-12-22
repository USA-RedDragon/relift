import json
import struct
import sys
from pathlib import Path

pack = Path(sys.argv[1])
(capture,) = pack.glob('diff-*/capture.json')
report = json.loads(capture.read_bytes())
assert report['dropped_bytes'] == 0
key = (pack / 'kernel.key').read_text()
arena = capture.with_name('arena.bin').read_bytes()
assert len(report['dispatches']) == 2
for i, (dispatch, pixel) in enumerate(zip(report['dispatches'], (b'\x25\x3d\x7f\xff', b'\x81\x14\x2b\xff'))):
    assert dispatch['key'] == key and dispatch['groups'] == [1, 1, 1], dispatch
    assert dispatch['indirect'] == 0 and dispatch['post_dropped'] == 0, dispatch
    assert 'c1' not in dispatch and dispatch['push'] == '', dispatch
    src, dst = sorted(dispatch['textures'], key=lambda t: t['image'])
    assert (src['id'], src['image'], dst['id'], dst['image']) == (15 + i, 0, 17 + i, 1), dispatch
    c0 = capture.with_name(dispatch['c0']).read_bytes()
    tex_slot, img_slot = struct.unpack_from('<QQ', c0, 0x160)
    assert tex_slot & 0xfffff == src['slot'] and img_slot == dst['slot'], dispatch
    assert src['pre_span'] >= 0 and dst['post_span'] >= 0, dispatch
    src_span, dst_span = (report['spans'][j] for j in (src['pre_span'], dst['post_span']))
    for span in (src_span, dst_span):
        assert span['size'] == 4 and arena[span['at']:span['at'] + 4] == pixel, span
print('2 CUDA launches: exact c0 slots, sampled input bytes, and storage image output bytes')
