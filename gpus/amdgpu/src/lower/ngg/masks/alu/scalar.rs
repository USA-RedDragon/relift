//! Concrete counterpart to `salu::{sop1,sop2,sop2_64,sopk,sopc}`. The
//! operation table pairs each computation with its architectural flag effect.
//! Unknown computations invalidate only the outputs listed by that row.

use super::{
    EXEC, Inst, NggMaskProof, Proof, Tx, Value, Word, add_sub, extract, logic, mul_hi, op,
    pair_register, salu,
};

#[derive(Clone, Copy)]
enum Flag {
    Keep,
    Nonzero,
    Explicit,
}

type Eval = fn(u64, u64) -> (u64, bool);

fn first(x: u64, bits: u32, leading: bool) -> u64 {
    let x = x & (u64::MAX >> (64 - bits));
    if x == 0 {
        u64::from(u32::MAX)
    } else if leading {
        u64::from(x.leading_zeros() - (64 - bits))
    } else {
        u64::from(x.trailing_zeros())
    }
}

fn table(name: &str) -> Option<(Flag, Eval)> {
    use Flag::*;
    let row: (Flag, Eval) = match name {
        "S_ADD_I32" | "S_ADDK_I32" => (Explicit, |a, b| {
            let (r, f) = (a as i32).overflowing_add(b as i32);
            (r as u64, f)
        }),
        "S_SUB_I32" => (Explicit, |a, b| {
            let (r, f) = (a as i32).overflowing_sub(b as i32);
            (r as u64, f)
        }),
        "S_MUL_I32" | "S_MULK_I32" => (Keep, |a, b| (a.wrapping_mul(b), false)),
        "S_MUL_HI_U32" => (Keep, |a, b| {
            (u64::from(mul_hi(a as u32, b as u32, false)), false)
        }),
        "S_MUL_HI_I32" => (Keep, |a, b| {
            (u64::from(mul_hi(a as u32, b as u32, true)), false)
        }),
        "S_MIN_U32" => (Explicit, |a, b| (a.min(b), a < b)),
        "S_MAX_U32" => (Explicit, |a, b| (a.max(b), a > b)),
        "S_MIN_I32" => (Explicit, |a, b| {
            ((a as i32).min(b as i32) as u64, (a as i32) < b as i32)
        }),
        "S_MAX_I32" => (Explicit, |a, b| {
            ((a as i32).max(b as i32) as u64, (a as i32) > b as i32)
        }),
        "S_ABSDIFF_I32" => (Nonzero, |a, b| {
            (
                (a as i32).wrapping_sub(b as i32).unsigned_abs().into(),
                false,
            )
        }),
        "S_ABS_I32" => (Nonzero, |a, _| ((a as i32).unsigned_abs().into(), false)),
        "S_NOT_B32" | "S_NOT_B64" => (Nonzero, |a, _| (!a, false)),
        "S_LSHL_B32" => (Nonzero, |a, b| (a << (b & 31), false)),
        "S_LSHL_B64" => (Nonzero, |a, b| (a << (b & 63), false)),
        "S_LSHR_B32" => (Nonzero, |a, b| (a >> (b & 31), false)),
        "S_LSHR_B64" => (Nonzero, |a, b| (a >> (b & 63), false)),
        "S_ASHR_I32" => (Nonzero, |a, b| (((a as i32) >> (b & 31)) as u64, false)),
        "S_ASHR_I64" => (Nonzero, |a, b| (((a as i64) >> (b & 63)) as u64, false)),
        "S_BFM_B32" => (Keep, |a, b| (((1u64 << (a & 31)) - 1) << (b & 31), false)),
        "S_BFM_B64" => (Keep, |a, b| (((1u64 << (a & 63)) - 1) << (b & 63), false)),
        "S_BFE_I32" => (Nonzero, |a, b| {
            (
                extract(a, b as u32 & 31, (b >> 16) as u32 & 127, 32, true),
                false,
            )
        }),
        "S_BFE_U32" => (Nonzero, |a, b| {
            (
                extract(a, b as u32 & 31, (b >> 16) as u32 & 127, 32, false),
                false,
            )
        }),
        "S_BFE_I64" => (Nonzero, |a, b| {
            (
                extract(a, b as u32 & 63, (b >> 16) as u32 & 127, 64, true),
                false,
            )
        }),
        "S_BFE_U64" => (Nonzero, |a, b| {
            (
                extract(a, b as u32 & 63, (b >> 16) as u32 & 127, 64, false),
                false,
            )
        }),
        "S_BITSET0_B32" => (Keep, |a, b| (b & !(1u64 << (a & 31)), false)),
        "S_BITSET1_B32" => (Keep, |a, b| (b | (1u64 << (a & 31)), false)),
        "S_BITSET0_B64" => (Keep, |a, b| (b & !(1u64 << (a & 63)), false)),
        "S_BITSET1_B64" => (Keep, |a, b| (b | (1u64 << (a & 63)), false)),
        "S_BREV_B32" => (Keep, |a, _| ((a as u32).reverse_bits().into(), false)),
        "S_BREV_B64" => (Keep, |a, _| (a.reverse_bits(), false)),
        "S_BCNT0_I32_B32" => (Nonzero, |a, _| ((a as u32).count_zeros().into(), false)),
        "S_BCNT0_I32_B64" => (Nonzero, |a, _| (a.count_zeros().into(), false)),
        "S_BCNT1_I32_B32" | "S_BCNT1_I32_B64" => (Nonzero, |a, _| (a.count_ones().into(), false)),
        "S_FF0_I32_B32" => (Keep, |a, _| (first(!a, 32, false), false)),
        "S_FF0_I32_B64" => (Keep, |a, _| (first(!a, 64, false), false)),
        "S_FF1_I32_B32" | "S_FF1_I32_B64" => (Keep, |a, _| (first(a, 64, false), false)),
        "S_FLBIT_I32_B32" => (Keep, |a, _| (first(a, 32, true), false)),
        "S_FLBIT_I32_B64" => (Keep, |a, _| (first(a, 64, true), false)),
        "S_FLBIT_I32" => (Keep, |a, _| {
            (first(if (a as i32) < 0 { !a } else { a }, 32, true), false)
        }),
        "S_FLBIT_I32_I64" => (Keep, |a, _| {
            (first(if (a as i64) < 0 { !a } else { a }, 64, true), false)
        }),
        "S_SEXT_I32_I8" => (Keep, |a, _| (a as i8 as u64, false)),
        "S_SEXT_I32_I16" => (Keep, |a, _| (a as i16 as u64, false)),
        "S_BITREPLICATE_B64_B32" => (Keep, |a, _| {
            (
                (0..32).fold(0, |v, n| v | ((((a >> n) & 1) * 3) << (2 * n))),
                false,
            )
        }),
        "S_PACK_LL_B32_B16" => (Keep, |a, b| ((a & 65535) | (b << 16), false)),
        "S_PACK_LH_B32_B16" => (Keep, |a, b| ((a & 65535) | (b & 0xffff0000), false)),
        "S_PACK_HH_B32_B16" => (Keep, |a, b| ((a >> 16) | (b & 0xffff0000), false)),
        "S_AND_B32" | "S_AND_B64" => (Nonzero, |a, b| (logic("AND", a, b), false)),
        "S_OR_B32" | "S_OR_B64" => (Nonzero, |a, b| (logic("OR", a, b), false)),
        "S_XOR_B32" | "S_XOR_B64" => (Nonzero, |a, b| (logic("XOR", a, b), false)),
        "S_ANDN2_B32" | "S_ANDN2_B64" => (Nonzero, |a, b| (logic("ANDN2", a, b), false)),
        "S_ORN2_B32" | "S_ORN2_B64" => (Nonzero, |a, b| (logic("ORN2", a, b), false)),
        "S_NAND_B32" | "S_NAND_B64" => (Nonzero, |a, b| (logic("NAND", a, b), false)),
        "S_NOR_B32" | "S_NOR_B64" => (Nonzero, |a, b| (logic("NOR", a, b), false)),
        "S_XNOR_B32" | "S_XNOR_B64" => (Nonzero, |a, b| (logic("XNOR", a, b), false)),
        _ => return None,
    };
    Some(row)
}

fn compare(name: &str, a: Value, b: Value) -> Proof<Option<bool>> {
    let values = a.bits().zip(b.bits());
    if matches!(
        name,
        "S_BITCMP0_B32" | "S_BITCMP1_B32" | "S_BITCMP0_B64" | "S_BITCMP1_B64"
    ) {
        let mask = if name.ends_with("64") { 63 } else { 31 };
        return Ok(
            values.map(|(x, y)| ((x >> (y & mask)) & 1 != 0) == name.starts_with("S_BITCMP1"))
        );
    }
    let (relation, ty) = name
        .strip_prefix("S_CMP_")
        .or_else(|| name.strip_prefix("S_CMPK_"))
        .and_then(|s| s.split_once('_'))
        .ok_or("NGG integer predicate")?;
    if !matches!(ty, "I32" | "U32" | "U64") {
        return Err("NGG integer comparison type");
    }
    let code = salu::cmp_op(relation, ty == "I32").ok_or("NGG integer relation")?;
    Ok(values.map(|(x, y)| match code {
        op::I_EQUAL => x == y,
        op::I_NOT_EQUAL => x != y,
        op::S_GREATER_THAN => (x as i32) > y as i32,
        op::S_GREATER_THAN_EQUAL => (x as i32) >= y as i32,
        op::S_LESS_THAN => (x as i32) < y as i32,
        op::S_LESS_THAN_EQUAL => (x as i32) <= y as i32,
        op::U_GREATER_THAN => x > y,
        op::U_GREATER_THAN_EQUAL => x >= y,
        op::U_LESS_THAN => x < y,
        _ => x <= y,
    }))
}

impl NggMaskProof {
    fn update_exec(&mut self, name: &str, d: usize, src: Value) -> Proof<()> {
        if d == EXEC || !pair_register(d) {
            return Err("NGG overlapping save destination");
        }
        let a = src.bits().ok_or("NGG undefined mask pair")?;
        let b = self.exec();
        let mask = match name.split('_').nth(1) {
            Some("ANDN1") => !a & b,
            Some("ORN1") => !a | b,
            Some(kind @ ("AND" | "OR" | "XOR" | "ANDN2" | "ORN2" | "NAND" | "NOR" | "XNOR")) => {
                logic(kind, a, b)
            }
            _ => return Err("NGG integer EXEC operation"),
        };
        self.put(d, if name.contains("WREXEC") { mask } else { b });
        self.put(EXEC, mask);
        self.scc = Some(mask != 0);
        Ok(())
    }

    pub(in crate::lower::ngg::masks) fn scalar_step(&mut self, i: &Inst) -> Proof<()> {
        let name = i.name();
        let enc = i.encoding().name;
        if (name, enc) == ("S_NOP", "ENC_SOPP") {
            return Ok(());
        }
        if !matches!(
            enc,
            "ENC_SOP1"
                | "ENC_SOP2"
                | "ENC_SOPK"
                | "ENC_SOPC"
                | "SOP1_INST_LITERAL"
                | "SOP2_INST_LITERAL"
                | "SOPC_INST_LITERAL"
        ) {
            return Err("NGG mask scalar operation");
        }
        let d = i.field("SDST").unwrap_or(0) as usize;
        let wide = Tx::operand_bits(i, "SDST").0 == 64;
        let (a, b) = if enc == "ENC_SOPK" {
            let imm = i.raw[0] & 0xffff;
            let k = Value::known(u64::from(if name.ends_with("_U32") {
                imm
            } else {
                imm as i16 as u32
            }));
            if name == "S_MOVK_I32" {
                return self.publish(d, false, k);
            }
            let old = self.input_value(i, "SDST")?;
            if name == "S_CMOVK_I32" {
                (k, old)
            } else {
                (old, k)
            }
        } else {
            let a = self.input_value(i, "SSRC0")?;
            if name.ends_with("_SAVEEXEC_B64") || name.ends_with("_WREXEC_B64") {
                return self.update_exec(name, d, a);
            }
            let b = if name.starts_with("S_CMOV_") || name.starts_with("S_BITSET") {
                self.input_value(i, "SDST")?
            } else {
                self.input_value(i, "SSRC1")?
            };
            (a, b)
        };
        if name.starts_with("S_CMP") || name.starts_with("S_BITCMP") {
            self.scc = compare(name, a, b)?;
            return Ok(());
        }
        match name {
            "S_MOV_B32" | "S_MOV_B64" => return self.publish(d, wide, a),
            "S_CSELECT_B32" | "S_CSELECT_B64" | "S_CMOV_B32" | "S_CMOV_B64" | "S_CMOVK_I32" => {
                return self.publish(d, wide, Value::choose(self.scc, a, b));
            }
            _ => (),
        }
        let values = a.bits().zip(b.bits());
        let (effect, result) = match name {
            "S_ADD_U32" | "S_ADDC_U32" | "S_SUB_U32" | "S_SUBB_U32" | "S_LSHL1_ADD_U32"
            | "S_LSHL2_ADD_U32" | "S_LSHL3_ADD_U32" | "S_LSHL4_ADD_U32" => {
                let cin = if matches!(name, "S_ADDC_U32" | "S_SUBB_U32") {
                    self.scc
                } else {
                    Some(false)
                };
                let shift = if name.starts_with("S_LSHL") {
                    name.as_bytes()[6] - b'0'
                } else {
                    0
                };
                (
                    Flag::Explicit,
                    values.zip(cin).map(|((x, y), carry)| {
                        let shifted = (x as u32) << shift;
                        let sub = name.starts_with("S_SUB");
                        let (word, flag) = add_sub(shifted, y as u32, carry, sub);
                        let lost = shifted >> shift != x as u32;
                        (u64::from(word), (flag || !lost).then_some(flag))
                    }),
                )
            }
            _ => {
                let (effect, eval) = table(name).ok_or("NGG mask scalar operation")?;
                let result = values.map(|(x, y)| {
                    let (word, flag) = eval(x, y);
                    (word, Some(flag))
                });
                (effect, result)
            }
        };
        let value = result.map_or(Value(Word::Unknown, Word::Unknown), |(x, _)| {
            Value::known(if wide { x } else { u64::from(x as u32) })
        });
        self.publish(d, wide, value)?;
        self.scc = match effect {
            Flag::Keep => self.scc,
            Flag::Nonzero => value.bits().map(|x| x != 0),
            Flag::Explicit => result.and_then(|(_, f)| f),
        };
        Ok(())
    }
}
