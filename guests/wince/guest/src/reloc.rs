//! Base relocations: moving a mapped image from its preferred base to the
//! base it is loaded at.

use relift_wince_formats::pe::{Image, RelocKind};

/// What is wrong with a relocation entry.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum RelocFault {
    /// The type is none this machine defines.
    Unknown(u8),
    /// The MIPS jump relocations: the image is a MIPS image, which is not
    /// lifted.
    Mips,
    /// The fixup does not fit in the image.
    Outside,
    /// The words of a `MOVW` and `MOVT` pair are no such pair.
    NotMov32 {
        /// Whether the pair is in Thumb encoding.
        thumb: bool,
    },
}

impl std::fmt::Display for RelocFault {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            RelocFault::Unknown(n) => write!(f, "unknown relocation type {n}"),
            RelocFault::Mips => f.write_str("MIPS image"),
            RelocFault::Outside => f.write_str("the fixup is outside the image"),
            RelocFault::NotMov32 { thumb: false } => {
                f.write_str("the ARM_MOV32 fixup is not a MOVW and MOVT pair")
            }
            RelocFault::NotMov32 { thumb: true } => {
                f.write_str("the THUMB_MOV32 fixup is not a MOVW and MOVT pair")
            }
        }
    }
}

fn get16(image: &[u8], at: usize) -> Option<u16> {
    let b = image.get(at..at.checked_add(2)?)?;
    Some(u16::from_le_bytes([b[0], b[1]]))
}

fn get32(image: &[u8], at: usize) -> Option<u32> {
    let b = image.get(at..at.checked_add(4)?)?;
    Some(u32::from_le_bytes([b[0], b[1], b[2], b[3]]))
}

fn put16(image: &mut [u8], at: usize, v: u16) {
    image[at..at + 2].copy_from_slice(&v.to_le_bytes());
}

fn put32(image: &mut [u8], at: usize, v: u32) {
    image[at..at + 4].copy_from_slice(&v.to_le_bytes());
}

fn arm_imm16(word: u32) -> u32 {
    (word >> 4 & 0xF000) | (word & 0xFFF)
}

fn arm_with_imm16(word: u32, v: u32) -> u32 {
    (word & 0xFFF0_F000) | (v & 0xF000) << 4 | (v & 0xFFF)
}

fn thumb_imm16(hi: u16, lo: u16) -> u32 {
    (u32::from(hi) & 0xF) << 12
        | (u32::from(hi) >> 10 & 1) << 11
        | (u32::from(lo) >> 12 & 7) << 8
        | (u32::from(lo) & 0xFF)
}

fn thumb_with_imm16(hi: u16, lo: u16, v: u32) -> (u16, u16) {
    let hi = (hi & 0xFBF0) | (v >> 12 & 0xF) as u16 | ((v >> 11 & 1) as u16) << 10;
    let lo = (lo & 0x8F00) | ((v >> 8 & 7) as u16) << 12 | (v & 0xFF) as u16;
    (hi, lo)
}

fn arm_mov32(image: &mut [u8], at: usize, delta: u32) -> Result<(), RelocFault> {
    let (Some(lo), Some(hi)) = (get32(image, at), get32(image, at + 4)) else {
        return Err(RelocFault::Outside);
    };
    if lo & 0x0FF0_0000 != 0x0300_0000 || hi & 0x0FF0_0000 != 0x0340_0000 {
        return Err(RelocFault::NotMov32 { thumb: false });
    }
    let v = (arm_imm16(hi) << 16 | arm_imm16(lo)).wrapping_add(delta);
    put32(image, at, arm_with_imm16(lo, v & 0xFFFF));
    put32(image, at + 4, arm_with_imm16(hi, v >> 16));
    Ok(())
}

fn thumb_mov32(image: &mut [u8], at: usize, delta: u32) -> Result<(), RelocFault> {
    let (Some(h0), Some(l0), Some(h1), Some(l1)) = (
        get16(image, at),
        get16(image, at + 2),
        get16(image, at + 4),
        get16(image, at + 6),
    ) else {
        return Err(RelocFault::Outside);
    };
    if h0 & 0xFBF0 != 0xF240 || h1 & 0xFBF0 != 0xF2C0 || l0 & 0x8000 != 0 || l1 & 0x8000 != 0 {
        return Err(RelocFault::NotMov32 { thumb: true });
    }
    let v = (thumb_imm16(h1, l1) << 16 | thumb_imm16(h0, l0)).wrapping_add(delta);
    let (nh0, nl0) = thumb_with_imm16(h0, l0, v & 0xFFFF);
    let (nh1, nl1) = thumb_with_imm16(h1, l1, v >> 16);
    put16(image, at, nh0);
    put16(image, at + 2, nl0);
    put16(image, at + 4, nh1);
    put16(image, at + 6, nl1);
    Ok(())
}

/// Applies every base relocation of `image` to its mapped bytes `bytes`
/// for a load `delta` above the preferred base (wrapping, so a base below
/// the preferred one is a large delta).
///
/// # Errors
///
/// The RVA of the entry and its fault: a type the machine does not define,
/// a fixup past the end of the image, or a `MOVW` and `MOVT` fixup whose
/// words are other instructions.
pub fn apply(image: &Image<'_>, bytes: &mut [u8], delta: u32) -> Result<(), (u32, RelocFault)> {
    for block in &image.relocs {
        for r in &block.entries {
            let rva = block.page.wrapping_add(u32::from(r.offset & 0xFFF));
            let fail = |f: RelocFault| (rva, f);
            let at = rva as usize;
            match r.kind {
                RelocKind::Absolute => {}
                RelocKind::HighLow => {
                    let v = get32(bytes, at).ok_or(fail(RelocFault::Outside))?;
                    put32(bytes, at, v.wrapping_add(delta));
                }
                RelocKind::High => {
                    let v = get16(bytes, at).ok_or(fail(RelocFault::Outside))?;
                    put16(bytes, at, v.wrapping_add((delta >> 16) as u16));
                }
                RelocKind::Low => {
                    let v = get16(bytes, at).ok_or(fail(RelocFault::Outside))?;
                    put16(bytes, at, v.wrapping_add(delta as u16));
                }
                RelocKind::HighAdj => {
                    let v = get16(bytes, at).ok_or(fail(RelocFault::Outside))?;
                    let low = i32::from(r.param.unwrap_or(0) as i16);
                    let full = (u32::from(v) << 16)
                        .wrapping_add(low as u32)
                        .wrapping_add(delta)
                        .wrapping_add(0x8000);
                    put16(bytes, at, (full >> 16) as u16);
                }
                RelocKind::ArmMov32 => arm_mov32(bytes, at, delta).map_err(fail)?,
                RelocKind::ThumbMov32 => thumb_mov32(bytes, at, delta).map_err(fail)?,
                RelocKind::MipsJmpAddr | RelocKind::Mips16JmpAddr => {
                    return Err(fail(RelocFault::Mips));
                }
                RelocKind::Other(n) => return Err(fail(RelocFault::Unknown(n))),
            }
        }
    }
    Ok(())
}
