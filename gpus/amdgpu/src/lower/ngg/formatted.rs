use super::{Inst, Res, unsupported};
use std::ops::Range;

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
