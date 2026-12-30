use super::{Decode, Inst, Isa, Res, raw, unsupported};
use std::ops::Range;

#[derive(Default)]
pub(super) struct IndexSelection {
    early: [Option<usize>; 4],
    changed_entry: bool,
}

impl IndexSelection {
    pub(super) fn write(&mut self, i: &Inst, dst: Range<usize>) -> Res<()> {
        if self.early.iter().flatten().any(|r| dst.contains(r)) {
            return unsupported(i, "NGG packed early index overwritten");
        }
        self.changed_entry |= [5, 8].iter().any(|r| dst.contains(r));
        Ok(())
    }

    pub(super) fn select(
        &mut self,
        i: &Inst,
        slot: u32,
        reads: &raw::Reads,
        defined: &mut [bool; 256],
    ) -> Res<()> {
        let dst = (i.raw[0] >> 17 & 255) as usize;
        if slot >= 4
            || self.early[slot as usize].is_some()
            || i.raw[0] != 0x02001105 | ((dst as u32) << 17)
            || self.changed_entry
            || [5, 8].into_iter().any(|r| !defined[r])
            || [5, 8, dst].into_iter().any(|r| reads.vector_pending(r))
        {
            return unsupported(i, "NGG packed early index select");
        }
        self.write(i, dst..dst + 1)?;
        self.early[slot as usize] = Some(dst);
        defined[dst] = true;
        Ok(())
    }
}

/// The projected vertex runs in lane zero. Its VCC low bit is the
/// instance selector, so the mask chooses v8 for one and v5 for zero.
pub(super) fn packed(
    i: &Inst,
    slot: u32,
    count: u32,
    selection: &mut IndexSelection,
    reads: &mut raw::Reads,
    defined: &mut [bool; 256],
    vertex: &mut Vec<Inst>,
) -> Res<()> {
    let args = i.raw[1];
    let index = args & 255;
    if slot >= count
        || slot >= 4
        || args & !0xffff != ((8 + 5 * count + slot) << 24 | (2 + slot) << 16)
    {
        return unsupported(i, "NGG packed fetch slot");
    }
    let early = selection.early[slot as usize].take();
    if early.is_some_and(|selected| selected != index as usize)
        || early.is_none() && selection.changed_entry
    {
        return unsupported(i, "NGG packed fetch index definition");
    }
    let validation_src = early.map_or(5, |r| r as u32);
    let check = Isa::Ps5
        .decode(&[i.raw[0], (args & 0xffff00) | 0x80000000 | validation_src])
        .expect("direct index");
    let (_, dst) = indexed(&check, (1 << count) - 1)?;
    if reads.vector_pending(index as usize) {
        return unsupported(i, "NGG packed fetch overwrites index");
    }
    if i.name() == "BUFFER_LOAD_FORMAT_X" {
        if !defined[validation_src as usize] || dst.clone().any(|r| reads.vector_pending(r)) {
            return unsupported(i, "NGG formatted address or destination");
        }
        defined[dst.clone()].fill(true);
        reads.push_vector(dst.clone());
    } else if !reads.consume(&check, defined)? {
        return unsupported(i, "NGG packed fetch overwrites index");
    }
    selection.write(i, dst)?;
    if early.is_none() {
        selection.write(i, index as usize..index as usize + 1)?;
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
            "BUFFER_LOAD_FORMAT_X" => 1,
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
