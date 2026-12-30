use super::{MaskWidth, Tx, image_forms, images};
use crate::cfg::{Layout, is_branch};
use crate::{Decode, Inst, Isa};
use std::collections::BTreeMap;

type Check<T> = Result<T, &'static str>;

struct Registers {
    scalar: u128,
    vector: [bool; 256],
}

impl Registers {
    fn mark(&mut self, code: u32) {
        match code {
            0..=105 => self.scalar |= 1 << code,
            256..=511 => self.vector[code as usize - 256] = true,
            _ => (),
        }
    }

    fn pair(&mut self, code: u32) {
        if code <= 105 {
            self.scalar |= 3 << code;
        }
    }

    fn reserve(&mut self, i: &Inst) -> Check<()> {
        let [w, z, ..] = i.raw;
        let name = i.name();
        let dst = 256 + (w >> 17 & 255);
        let second = w >> 9 & 255;
        match i.encoding().name {
            "ENC_SMEM" => {
                let (d, n) = Tx::pixel_snapshot_span(i).map_err(|_| "lane spill load span")?;
                self.scalar |= ((1 << n) - 1) << d;
                let base = (w & 63) * 2;
                self.pair(base);
                if name.starts_with("S_BUFFER_") {
                    self.pair(base + 2);
                }
                self.mark(z >> 25);
            }
            _ if image_forms::sampled(name) => {
                self.scalar |= 255 << (4 * (z >> 16 & 31));
                self.scalar |= 15 << (4 * (z >> 21 & 31));
                for v in images::coordinates(i).map_err(|_| "lane spill image coordinates")? {
                    self.mark(256 + v);
                }
                for j in 0..image_forms::result_words(i) {
                    self.mark(256 + (z >> 8 & 255) + j);
                }
            }
            _ if name == "EXP" => {
                for v in z.to_le_bytes() {
                    self.mark(256 + u32::from(v));
                }
            }
            "ENC_VINTRP" => {
                self.mark(256 + (w >> 18 & 255));
                self.mark(256 + (w & 255));
            }
            "ENC_VOP1" | "VOP1_INST_LITERAL" | "ENC_VOP2" | "VOP2_INST_LITERAL"
            | "ENC_VOPC" | "VOPC_INST_LITERAL" => {
                self.mark(w & 511);
                if !name.starts_with("V_CMP") {
                    self.mark(dst);
                }
                if !i.encoding().name.contains("VOP1") {
                    self.mark(256 + second);
                }
            }
            "ENC_VOP3" | "VOP3_INST_LITERAL" => {
                if name.starts_with("V_CMP") {
                    self.pair(w & 255);
                } else {
                    self.mark(256 + (w & 255));
                }
                self.mark(z & 511);
                self.mark(z >> 9 & 511);
                self.mark(z >> 18 & 511);
                if name == "V_CNDMASK_B32" {
                    self.pair(z >> 18 & 511);
                }
            }
            "VOP1_VOP_SDWA" | "VOP2_VOP_SDWA" | "VOPC_VOP_SDWA_SDST_ENC" => {
                self.mark((z & 255) + if z & (1 << 23) == 0 { 256 } else { 0 });
                self.mark(second + if z >> 31 == 0 { 256 } else { 0 });
                if name.starts_with("V_CMP") {
                    self.pair(z >> 8 & 127);
                } else {
                    self.mark(dst);
                }
            }
            enc if enc.contains("SOP") => {
                self.pair(w >> 16 & 127);
                self.pair(w & 255);
                self.pair(w >> 8 & 255);
            }
            _ => return Err("lane spill unknown register footprint"),
        }
        Ok(())
    }

    fn allocate(&mut self) -> Check<u32> {
        let r = (0..=105).rev().find(|&r| self.scalar & (1 << r) == 0)
            .ok_or("lane spill no free scalar")?;
        self.mark(r);
        Ok(r)
    }
}

#[derive(Clone, Copy)]
struct Access {
    vector: u32,
    lane: u32,
    write: bool,
    scalar: u32,
}

fn access(i: &Inst, width: MaskWidth) -> Check<Option<Access>> {
    let write = match i.name() {
        "V_WRITELANE_B32" => true,
        "V_READLANE_B32" => false,
        _ => return Ok(None),
    };
    let [w, z, ..] = i.raw;
    if !matches!(i.encoding().name, "ENC_VOP3" | "VOP3_INST_LITERAL")
        || w & 0xff00 != 0 || z >> 18 != 0
    {
        return Err("lane spill encoding");
    }
    let index = match z >> 9 & 511 {
        c @ 128..=192 => c - 128,
        c @ 193..=208 => 192u32.wrapping_sub(c),
        _ => return Err("lane spill dynamic index"),
    };
    let lane = index & if width.bits == 1 { 31 } else { 63 };
    let src = z & 511;
    let dst = w & 255;
    let (vector, scalar) = if write {
        if !matches!(src, 0..=105 | 128..=208 | 240..=248 | 255) {
            return Err("lane spill scalar input");
        }
        (dst, src)
    } else {
        if src < 256 || dst > 105 {
            return Err("lane spill scalar output");
        }
        (src - 256, dst)
    };
    Ok(Some(Access { vector, lane, write, scalar }))
}

/// Project private lane slots into fresh scalar registers, retaining word offsets.
/// Run snapshot, coverage and operand proofs on the result, not the original.
pub fn project_pixel_lanes(program: &[Inst], users: u32, wide: bool) -> Check<Option<Vec<Inst>>> {
    if !program.iter().any(|i| matches!(i.name(), "V_WRITELANE_B32" | "V_READLANE_B32")) {
        return Ok(None);
    }
    if users > 32 {
        return Err("lane spill user count");
    }
    let width = MaskWidth::from_wide(wide);
    let layout = Layout::new(program).ok_or("lane spill layout")?;
    let mut registers = Registers { scalar: (2 << users) - 1, vector: [false; 256] };
    registers.vector[..4].fill(true);
    let mut skip = 0;
    let mut accesses = Vec::with_capacity(program.len());
    for (k, i) in program.iter().enumerate() {
        if i.isa != Isa::Ps5 {
            return Err("lane spill ISA");
        }
        if is_branch(i.name()) {
            let end = layout.target(k).filter(|&j| j > k && j < program.len())
                .ok_or("lane spill unresolved edge")?;
            skip = skip.max(end);
        }
        let a = access(i, width)?;
        if let Some(a) = a {
            if k < skip {
                return Err("lane spill bypass");
            }
            registers.mark(a.scalar);
        } else {
            registers.reserve(i)?;
        }
        accesses.push(a);
    }
    let nop = Isa::Ps5.decode(&[0xbf80_0000]).map_err(|_| "lane spill NOP")?;
    let mut out = Vec::with_capacity(program.len());
    let mut slots = BTreeMap::new();
    for (i, a) in program.iter().zip(accesses) {
        let Some(a) = a else {
            out.push(*i);
            continue;
        };
        if registers.vector[a.vector as usize] {
            return Err("lane spill vector alias");
        }
        let slot = (a.vector, a.lane);
        let (dst, src, literal) = if a.write {
            if a.scalar > 105 {
                slots.insert(slot, (a.scalar, i.raw[2]));
                out.extend(std::iter::repeat_n(nop, i.words()));
                continue;
            }
            let temp = match slots.get(&slot) {
                Some(&(r @ 0..=105, _)) => r,
                _ => registers.allocate()?,
            };
            slots.insert(slot, (temp, 0));
            (temp, a.scalar, 0)
        } else {
            let &(src, literal) = slots.get(&slot).ok_or("lane spill undefined slot")?;
            (a.scalar, src, literal)
        };
        let mov = Isa::Ps5.decode(&[0xbe80_0300 | dst << 16 | src, literal])
            .map_err(|_| "lane spill move")?;
        out.push(mov);
        out.extend(std::iter::repeat_n(nop, i.words() - mov.words()));
    }
    Ok(Some(out))
}
