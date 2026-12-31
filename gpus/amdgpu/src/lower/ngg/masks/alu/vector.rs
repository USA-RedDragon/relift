//! `valu::vcarry` and `valu` integer VOP order, sharing the NGG address
//! evaluator and the scalar proof's carry, bitfield and multiply primitives.
use super::{
    EXEC, Inst, NggMaskProof, Proof, VCC, Value, Word, add_sub, extract, mul_hi, pair_register,
};
use crate::lower::ngg::{cull::payload::address_word, masks::active};
use crate::lower::valu::measured_word_alias;

#[derive(Clone, Copy)]
enum Action {
    Move,
    Word(fn(u32, u32, u32) -> u32),
    Address,
    Select,
    Carry,
    ShiftPair,
    Count,
}

fn signed24(x: u32) -> u32 {
    (((x << 8) as i32) >> 8) as u32
}

fn action(name: &str) -> Proof<Action> {
    use Action::*;
    Ok(match name {
        "V_MOV_B32" => Move,
        "V_BCNT_U32_B32" => Word(|x, y, _| x.count_ones().wrapping_add(y)),
        "V_MIN_U32" => Word(|x, y, _| x.min(y)),
        "V_MAX_U32" => Word(|x, y, _| x.max(y)),
        "V_MIN_I32" => Word(|x, y, _| (x as i32).min(y as i32) as u32),
        "V_MAX_I32" => Word(|x, y, _| (x as i32).max(y as i32) as u32),
        "V_MIN3_U32" => Word(|x, y, z| x.min(y).min(z)),
        "V_MAX3_U32" => Word(|x, y, z| x.max(y).max(z)),
        "V_MIN3_I32" => Word(|x, y, z| (x as i32).min(y as i32).min(z as i32) as u32),
        "V_MAX3_I32" => Word(|x, y, z| (x as i32).max(y as i32).max(z as i32) as u32),
        "V_MED3_U32" => Word(|x, y, z| x.min(y).max(x.max(y).min(z))),
        "V_MED3_I32" => Word(|x, y, z| {
            let (x, y, z) = (x as i32, y as i32, z as i32);
            x.min(y).max(x.max(y).min(z)) as u32
        }),
        "V_NOT_B32" => Word(|x, _, _| !x),
        "V_AND_B32" | "V_OR_B32" | "V_XOR_B32" | "V_ADD_NC_U32" | "V_LSHLREV_B32"
        | "V_LSHRREV_B32" | "V_LSHL_ADD_U32" | "V_ADD_LSHL_U32" | "V_LSHL_OR_B32" => Address,
        "V_ASHRREV_I32" => Word(|x, y, _| (y as i32).wrapping_shr(x) as u32),
        "V_LSHLREV_B64" | "V_LSHRREV_B64" | "V_ASHRREV_I64" => ShiftPair,
        "V_AND_OR_B32" => Word(|x, y, z| (x & y) | z),
        "V_OR3_B32" => Word(|x, y, z| x | y | z),
        "V_XOR3_B32" => Word(|x, y, z| x ^ y ^ z),
        "V_ADD3_U32" => Word(|x, y, z| x.wrapping_add(y).wrapping_add(z)),
        "V_ADD_NC_I32" => Word(|x, y, _| x.wrapping_add(y)),
        "V_SUB_NC_U32" | "V_SUB_NC_I32" => Word(|x, y, _| x.wrapping_sub(y)),
        "V_SUBREV_NC_U32" => Word(|x, y, _| y.wrapping_sub(x)),
        "V_ADD_CO_U32" | "V_SUB_CO_U32" | "V_SUBREV_CO_U32" | "V_ADD_CO_CI_U32"
        | "V_SUB_CO_CI_U32" | "V_SUBREV_CO_CI_U32" => Carry,
        "V_CNDMASK_B32" => Select,
        "V_MUL_LO_U32" => Word(|x, y, _| x.wrapping_mul(y)),
        "V_MUL_HI_U32" => Word(|x, y, _| mul_hi(x, y, false)),
        "V_MUL_HI_I32" => Word(|x, y, _| mul_hi(x, y, true)),
        "V_MUL_I32_I24" => Word(|x, y, _| signed24(x).wrapping_mul(signed24(y))),
        "V_MUL_U32_U24" => Word(|x, y, _| (x & 0xffffff).wrapping_mul(y & 0xffffff)),
        "V_MUL_HI_I32_I24" => Word(|x, y, _| mul_hi(signed24(x), signed24(y), true)),
        "V_MUL_HI_U32_U24" => Word(|x, y, _| mul_hi(x & 0xffffff, y & 0xffffff, false)),
        "V_BFM_B32" => Word(|x, y, _| ((1u32 << (x & 31)) - 1).wrapping_shl(y)),
        "V_BFE_U32" => Word(|x, y, z| extract(x.into(), y & 31, z & 31, 32, false) as u32),
        "V_BFE_I32" => Word(|x, y, z| extract(x.into(), y & 31, z & 31, 32, true) as u32),
        "V_BFI_B32" => Word(|x, y, z| (x & y) | (!x & z)),
        "V_MBCNT_LO_U32_B32" | "V_MBCNT_HI_U32_B32" => Count,
        _ => return Err("NGG mask vector operation"),
    })
}

pub(in crate::lower::ngg::masks) fn mask_alias(
    i: &Inst,
    d: usize,
    a: usize,
    b: usize,
) -> Proof<()> {
    for (r, other) in [(a, b), (b, a)] {
        if (r == d || r == d + 1 || d == VCC && r == 251 || d == EXEC && r == 252)
            && !(d <= VCC
                && other >= 256
                && (!i.encoding().name.contains("SDWA") || i.raw[1] & 0x7f7f0000 == 0x06060000)
                && measured_word_alias(i, d as u32, &[r as u32]))
        {
            return Err("NGG unpredictable mask overlap");
        }
    }
    Ok(())
}

fn source(i: &Inst, field: &str) -> usize {
    if i.op()
        .operands
        .iter()
        .any(|o| o.input && o.field == Some(field))
    {
        i.field(field).unwrap_or(128) as usize
    } else {
        128
    }
}

impl NggMaskProof {
    /// Like `valu::lane_access`, indexed access ignores EXEC; firstlane
    /// instead needs a proved active source, including the upper half.
    fn lane_access(&mut self, i: &Inst) -> Proof<()> {
        if !crate::cfg::ngg::plain(i) {
            return Err("NGG integer modifiers");
        }
        let d = i.field("VDST").ok_or("NGG lane destination")? as usize;
        let a = source(i, "SRC0");
        let lane = if i.name() == "V_READFIRSTLANE_B32" {
            if self.exec() == 0 {
                return Err("NGG empty first lane");
            }
            self.exec().trailing_zeros() as usize
        } else {
            let b = source(i, "SRC1");
            if b >= 256 || i.name() == "V_READLANE_B32" && b == d {
                return Err("NGG lane index alias or encoding");
            }
            self.operand(i, b, 0)?.bits()? as usize & 63
        };
        if i.name() == "V_WRITELANE_B32" {
            if a >= 256 {
                return Err("NGG lane scalar source");
            }
            self.vector[d][lane] = self.operand(i, a, 0)?;
            return Ok(());
        }
        if a < 256 || d > 127 {
            return Err("NGG lane read encoding");
        }
        let value = self.operand(i, a, lane)?.ready()?;
        if d >= VCC {
            value.bits()?;
        }
        self.publish(d, false, Value::narrow(value))
    }

    fn shift_pair(&mut self, i: &Inst, d: usize, a: usize, b: usize) -> Proof<()> {
        if d == 255 || b == 511 {
            return Err("NGG integer vector pair");
        }
        for lane in active(self.exec()) {
            let x = self.operand(i, a, lane)?.value();
            let y = if b >= 256 {
                Value(self.operand(i, b, lane)?, self.operand(i, b + 1, lane)?)
            } else {
                self.input_value(i, "SRC1")?
            };
            let result = x.zip(y.bits()).map(|(n, y)| match i.name() {
                "V_LSHLREV_B64" => y.wrapping_shl(n),
                "V_LSHRREV_B64" => y.wrapping_shr(n),
                _ => (y as i64).wrapping_shr(n) as u64,
            });
            self.vector[d][lane] = Word::from_bits(result.map(|x| x as u32));
            self.vector[d + 1][lane] = Word::from_bits(result.map(|x| (x >> 32) as u32));
        }
        Ok(())
    }

    pub(in crate::lower::ngg::masks) fn vector_step(&mut self, i: &Inst) -> Proof<()> {
        let name = i.name();
        let enc = i.encoding().name;
        if enc.contains("DPP") {
            return Err("NGG integer DPP");
        }
        let opaque = super::opaque::effect(name);
        let controls = super::Controls::decode(i, opaque.is_some())?;
        if let Some(effect) = opaque {
            return self.invalidate(i, &controls, effect);
        }
        if name.starts_with("V_CMP") {
            return self.compare(i, &controls);
        }
        if matches!(
            name,
            "V_READFIRSTLANE_B32" | "V_READLANE_B32" | "V_WRITELANE_B32"
        ) {
            return self.lane_access(i);
        }
        let act = action(name)?;
        let carry = matches!(act, Action::Carry);
        let uses_mask = matches!(act, Action::Select) || name.contains("_CI_");
        let sdst = super::destination(i);
        if matches!(enc, "VOP3_SDST_ENC" | "VOP3_SDST_ENC_INST_LITERAL") {
            if !carry
                || i.raw[0] & 0x8000 != 0
                || i.raw[1] >> 27 != 0
                || !uses_mask && !matches!(i.raw[1] >> 18, 0 | 128)
            {
                return Err("NGG integer modifiers");
            }
        } else if !enc.contains("SDWA")
            && !matches!(name, "V_MOV_B32" | "V_CNDMASK_B32")
            && !crate::cfg::ngg::plain(i)
        {
            return Err("NGG integer modifiers");
        }
        let d = i.field("VDST").ok_or("NGG integer vector destination")? as usize;
        let a = source(i, "SRC0");
        let b = i
            .field("VSRC1")
            .map_or_else(|| source(i, "SRC1"), |r| 256 + r as usize);
        let (a, b) = controls.regs(i, (a, b));
        if matches!(act, Action::ShiftPair) {
            return self.shift_pair(i, d, a, b);
        }
        if carry && sdst != 125 {
            if !pair_register(sdst) {
                return Err("NGG integer carry destination");
            }
            mask_alias(i, sdst, a, b)?;
        }
        let mask = if !uses_mask {
            Value::known(0)
        } else if i.field("SRC2").is_some() {
            self.input_value(i, "SRC2")?
        } else {
            Value(self.scalar[VCC].data()?, self.scalar[VCC + 1].data()?)
        };
        let c = if uses_mask { 128 } else { source(i, "SRC2") };
        let mut votes = [Some(0u32); 2];
        for lane in active(self.exec()) {
            let left = controls.input(0, self.operand(i, a, lane)?);
            let right = controls.input(1, self.operand(i, b, lane)?);
            let cond = if lane < 32 { mask.0 } else { mask.1 }
                .value()
                .map(|x| x & (1 << (lane % 32)) != 0);
            if uses_mask && cond.is_none() {
                return Err("NGG undefined vector condition");
            }
            let pair = left.value().zip(right.value());
            let result = match act {
                Action::Move => left,
                Action::Select => Word::choose(cond, right, left),
                Action::Carry => {
                    let out = pair.zip(cond).map(|((x, y), cin)| {
                        let (x, y) = if name.starts_with("V_SUBREV") {
                            (y, x)
                        } else {
                            (x, y)
                        };
                        add_sub(x, y, cin, name.starts_with("V_SUB"))
                    });
                    let half = &mut votes[lane / 32];
                    *half = half
                        .zip(out)
                        .map(|(old, (_, bit))| old | (u32::from(bit) << (lane % 32)));
                    Word::from_bits(out.map(|(word, _)| word))
                }
                Action::Count => Word::from_bits(pair.map(|(mask, add)| {
                    let start = if name == "V_MBCNT_LO_U32_B32" { 0 } else { 32 };
                    let before = (1u64 << lane.saturating_sub(start).min(32)) - 1;
                    add.wrapping_add((before as u32 & mask).count_ones())
                })),
                Action::Word(_) | Action::Address => {
                    let third = self.operand(i, c, lane)?.value();
                    match pair.zip(third) {
                        Some(((x, y), z)) => Word::Known(if let Action::Word(f) = act {
                            f(x, y, z)
                        } else {
                            address_word(name, x, y, z).ok_or("NGG integer address")?
                        }),
                        None => Word::Unknown,
                    }
                }
                Action::ShiftPair => return Err("NGG integer pair dispatch"),
            };
            self.vector[d][lane] = controls.output(result, self.vector[d][lane])?;
        }
        if carry {
            self.publish(
                sdst,
                true,
                Value(Word::from_bits(votes[0]), Word::from_bits(votes[1])),
            )?;
        }
        Ok(())
    }
}
