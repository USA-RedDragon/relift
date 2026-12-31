//! Scalar instruction shapes come from the decoder operand table shared with
//! `salu`. Snapshot both words before updating either half, including SCC,
//! VCCZ and EXECZ aliases. Only EXEC must stay concrete between steps.

use super::{EXEC, Inst, NggMaskProof, Proof, VCC, Word, inline, pair_register};
use crate::lower::{salu, tx::Tx};
use relift_gpu_nv::spirv::op;

mod controls;
mod opaque;
mod scalar;
mod vector;

pub(super) use controls::{Controls, destination};
pub(super) use vector::mask_alias;

impl Word {
    pub(super) fn from_bits(bits: Option<u32>) -> Self {
        bits.map_or(Self::Unknown, Self::Known)
    }
    fn data(self) -> Proof<Self> {
        if self == Self::Unknown {
            Ok(self)
        } else {
            self.ready()
        }
    }
    fn choose(cond: Option<bool>, yes: Self, no: Self) -> Self {
        match cond {
            Some(true) => yes,
            Some(false) => no,
            None if yes == no => yes,
            None => Self::Unknown,
        }
    }
}

#[derive(Clone, Copy)]
struct Value(Word, Word);

impl Value {
    fn known(x: u64) -> Self {
        Self(Word::Known(x as u32), Word::Known((x >> 32) as u32))
    }
    fn narrow(w: Word) -> Self {
        Self(w, Word::Known(0))
    }
    fn bits(self) -> Option<u64> {
        Some(u64::from(self.0.value()?) | u64::from(self.1.value()?) << 32)
    }
    fn choose(cond: Option<bool>, yes: Self, no: Self) -> Self {
        Self(
            Word::choose(cond, yes.0, no.0),
            Word::choose(cond, yes.1, no.1),
        )
    }
}

impl NggMaskProof {
    pub(super) fn operand(&self, i: &Inst, r: usize, lane: usize) -> Proof<Word> {
        let bits = match r {
            0..=107 | 124 | 126..=127 => return self.scalar[r].data(),
            125 => Some(0),
            128..=208 => Some(inline(r)? as u32),
            240..=248 => Some(salu::F32_INLINE[r - 240]),
            251 => Value(self.scalar[VCC].data()?, self.scalar[VCC + 1].data()?)
                .bits()
                .map(|x| u32::from(x == 0)),
            252 => Some(u32::from(self.exec() == 0)),
            253 => self.scc.map(u32::from),
            255 => Some(i.field("LITERAL").ok_or("NGG missing integer literal")?),
            256..=511 => return self.vector[r - 256][lane].data(),
            _ => return Err("NGG integer source encoding"),
        };
        Ok(Word::from_bits(bits))
    }

    fn input_value(&self, i: &Inst, field: &str) -> Proof<Value> {
        let Some(r) = i.field(field).map(|r| r as usize) else {
            return Ok(Value::known(0));
        };
        let (width, signed) = Tx::operand_bits(i, field);
        if width != 64 {
            return Ok(Value::narrow(self.operand(i, r, 0)?));
        }
        match r {
            _ if pair_register(r) => Ok(Value(self.scalar[r].data()?, self.scalar[r + 1].data()?)),
            128..=208 => Ok(Value::known(inline(r)?)),
            240..=248 => Ok(Value::known(salu::F64_INLINE[r - 240])),
            255 if signed => Ok(Value::known(
                self.operand(i, r, 0)?.bits()? as i32 as i64 as u64
            )),
            125 | 251..=253 | 255 => Ok(Value::narrow(self.operand(i, r, 0)?)),
            _ => Err("NGG integer pair source"),
        }
    }

    fn publish(&mut self, d: usize, wide: bool, value: Value) -> Proof<()> {
        if d == 125 {
            return Ok(());
        }
        if wide && !pair_register(d) || !wide && (108..124).contains(&d) {
            return Err("NGG integer destination");
        }
        if d >= EXEC {
            let bits = value.bits().ok_or("NGG undefined EXEC result")?;
            let full = if wide {
                bits
            } else if d == EXEC {
                self.exec() & !u64::from(u32::MAX) | bits as u32 as u64
            } else {
                self.exec() & u64::from(u32::MAX) | bits << 32
            };
            self.put(EXEC, full);
        } else {
            self.scalar[d] = value.0;
            if wide {
                self.scalar[d + 1] = value.1;
            }
        }
        Ok(())
    }
}

fn logic(kind: &str, a: u64, b: u64) -> u64 {
    salu::logic(
        &mut (),
        kind,
        a,
        b,
        |_, code, x, y| match code {
            op::BITWISE_AND => x & y,
            op::BITWISE_OR => x | y,
            _ => x ^ y,
        },
        |_, x| !x,
    )
}

fn add_sub(a: u32, b: u32, carry: bool, sub: bool) -> (u32, bool) {
    let right = u64::from(b) + u64::from(carry);
    if sub {
        (a.wrapping_sub(right as u32), u64::from(a) < right)
    } else {
        let sum = u64::from(a) + right;
        (sum as u32, sum > u64::from(u32::MAX))
    }
}

fn extract(x: u64, off: u32, width: u32, bits: u32, signed: bool) -> u64 {
    let count = width.min(bits - off);
    if count == 0 {
        return 0;
    }
    let shift = 64 - count;
    let high = (x >> off) << shift;
    if signed {
        ((high as i64) >> shift) as u64
    } else {
        high >> shift
    }
}

fn mul_hi(a: u32, b: u32, signed: bool) -> u32 {
    if signed {
        ((i64::from(a as i32) * i64::from(b as i32)) >> 32) as u32
    } else {
        ((u64::from(a) * u64::from(b)) >> 32) as u32
    }
}
