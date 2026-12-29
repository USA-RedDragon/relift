use super::{Decode, Inst, Isa, Res, raw, unsupported};
use std::ops::Range;

/// The projected vertex runs in lane zero. Its VCC low bit is the
/// instance selector, so the mask chooses v8 for one and v5 for zero.
pub(super) fn packed(
    i: &Inst,
    slot: u32,
    count: u32,
    early_index: Option<u32>,
    reads: &mut raw::Reads,
    defined: &mut [bool; 256],
    vertex: &mut Vec<Inst>,
) -> Res<()> {
    let args = i.raw[1];
    let index = args & 255;
    if slot >= count
        || matches!(index, 5 | 8)
        || early_index.is_some_and(|selected| selected != index)
        || args & !0xffff != ((8 + 5 * count + slot) << 24 | (2 + slot) << 16)
    {
        return unsupported(i, "NGG packed fetch slot");
    }
    let check = Isa::Ps5
        .decode(&[i.raw[0], (args & 0xffff00) | 0x80000005])
        .expect("direct index");
    let (_, dst) = indexed(&check, (1 << count) - 1)?;
    if slot + 1 < count && [5, 8].iter().any(|r| dst.contains(r))
        || reads.vector_pending(index as usize)
        || !reads.consume(&check, defined)?
    {
        return unsupported(i, "NGG packed fetch overwrites index");
    }
    if early_index.is_none() {
        vertex.push(
            Isa::Ps5
                .decode(&[0xbeea0300 | (8 + 4 * count + slot)])
                .expect("s_mov_b32 vcc_lo, selector"),
        );
        vertex.push(
            Isa::Ps5
                .decode(&[0x02001105 | index << 17])
                .expect("v_cndmask_b32 vaddr, v5, v8, vcc_lo"),
        );
    }
    defined[index as usize] = true;
    vertex.push(*i);
    Ok(())
}

pub(super) fn indexed(i: &Inst, quads: u32) -> Res<(usize, Range<usize>)> {
    let [control, args] = [i.raw[0], i.raw[1]];
    let q = args >> 16 & 31;
    let src = (args & 255) as usize;
    let dst = (args >> 8 & 255) as usize;
    let end = dst
        + match i.name() {
            "BUFFER_LOAD_FORMAT_XY" => 2,
            "BUFFER_LOAD_FORMAT_XYZ" => 3,
            "BUFFER_LOAD_FORMAT_XYZW" => 4,
            _ => return unsupported(i, "NGG formatted width"),
        };
    if control & 0xfc03ffff != 0xe0002000 || args >> 21 != 0x400 {
        return unsupported(
            i,
            &format!(
                "NGG format=descriptor idxen={} offen={} offset={} soffset={}",
                control >> 13 & 1,
                control >> 12 & 1,
                control & 4095,
                args >> 24
            ),
        );
    }
    if q < 2 || quads & (1 << (q - 2)) == 0 || end > 256 {
        return unsupported(i, "NGG formatted direct V# or VGPR range");
    }
    Ok((src, dst..end))
}
