//! Reuse `valu::Subword` for the selection map. Apply sign extension,
//! then ABS, then NEG as in `Tx::arg`. A preserved portion is never zeroed.
use super::{Inst, Proof, VCC, Word, extract};
use crate::lower::valu::Subword;

pub(in crate::lower::ngg::masks) struct Controls {
    src: [u32; 2],
    parts: [Subword; 2],
    dst: Subword,
    unused: u32,
    sdwa: bool,
}

impl Controls {
    pub(in crate::lower::ngg::masks) fn decode(i: &Inst, opaque: bool) -> Proof<Self> {
        let sdwa = i.encoding().name.contains("SDWA");
        let word = i.raw[1];
        let signs = matches!(i.name(), "V_MOV_B32" | "V_CNDMASK_B32");
        let mut src = [6; 2];
        if sdwa {
            src = [(word >> 16) & 255, word >> 24];
            if word & 0x4040_0000 != 0
                || src.iter().any(|c| c & 7 == 7)
                || !opaque && !signs && word & 0x3030_0000 != 0
            {
                return Err("NGG integer SDWA");
            }
            if !opaque && (i.field("CLAMP").unwrap_or(0) != 0 || i.field("OMOD").unwrap_or(0) != 0)
            {
                return Err("NGG integer SDWA modifiers");
            }
            if i.encoding().name == "VOP2_VOP_SDWA_SDST_ENC"
                && !matches!((word >> 8) & 255, 6 | 14 | 22)
            {
                return Err("NGG ambiguous SDWA carry destination");
            }
        } else if signs && matches!(i.encoding().name, "ENC_VOP3" | "VOP3_INST_LITERAL") {
            let count = if i.name() == "V_MOV_B32" { 1 } else { 2 };
            let allowed = (1u32 << count) - 1;
            if i.raw[0] & 0xff00 & !(allowed << 8) != 0
                || word >> 27 & !(allowed << 2) != 0
                || count == 1
                    && (!matches!(word >> 9 & 511, 0 | 128) || !matches!(word >> 18 & 511, 0 | 128))
            {
                return Err("NGG integer modifiers");
            }
            for (k, ctrl) in src.iter_mut().enumerate() {
                *ctrl |= ((i.raw[0] >> (8 + k)) & 1) << 5 | ((word >> (29 + k)) & 1) << 4;
            }
        }
        let dst =
            Subword::new(i, i.field("DST_SEL").unwrap_or(6)).map_err(|_| "NGG integer SDWA")?;
        let unused = i.field("DST_UNUSED").unwrap_or(0);
        if unused == 3 {
            return Err("NGG integer SDWA");
        }
        let part = |c: u32| Subword::new(i, c & 7).map_err(|_| "NGG integer SDWA");
        Ok(Self {
            src,
            dst,
            unused,
            sdwa,
            parts: [part(src[0])?, part(src[1])?],
        })
    }

    pub(in crate::lower::ngg::masks) fn regs(
        &self,
        i: &Inst,
        plain: (usize, usize),
    ) -> (usize, usize) {
        if !self.sdwa {
            return plain;
        }
        let reg = |name, k: usize| {
            i.field(name).map_or(128, |c| {
                c as usize + if self.src[k] & 128 == 0 { 256 } else { 0 }
            })
        };
        (reg("VSRC0", 0), reg("VSRC1", 1))
    }

    pub(in crate::lower::ngg::masks) fn input(&self, k: usize, value: Word) -> Word {
        let c = self.src[k];
        if c & 63 == 6 {
            return value;
        }
        Word::from_bits(value.value().map(|bits| {
            let Subword { shift, width } = self.parts[k];
            let mut x = extract(bits.into(), shift, width, 32, c & 8 != 0) as u32;
            if c & 32 != 0 {
                x &= 0x7fffffff;
            }
            if c & 16 != 0 {
                x ^= 0x80000000;
            }
            x
        }))
    }

    pub(in crate::lower::ngg::masks) fn output(&self, value: Word, old: Word) -> Proof<Word> {
        if self.dst.width == 32 {
            return Ok(value);
        }
        let mask = u32::MAX >> (32 - self.dst.width);
        let kept = if self.unused == 2 {
            old.data()?.value().map(|x| x & !(mask << self.dst.shift))
        } else {
            Some(0)
        };
        Ok(Word::from_bits(value.value().zip(kept).map(
            |(x, other)| {
                let part = extract(x.into(), 0, self.dst.width, 32, self.unused == 1) as u32;
                other | part << self.dst.shift
            },
        )))
    }
}

pub(in crate::lower::ngg::masks) fn destination(i: &Inst) -> usize {
    if i.field("SD") == Some(0) {
        VCC
    } else {
        i.field("SDST").unwrap_or(VCC as u32) as usize
    }
}
