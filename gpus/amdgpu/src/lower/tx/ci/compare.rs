use super::{EXEC_LO, Res, Tx, VCC_LO, stop};

#[derive(Clone, Copy)]
pub(super) enum Input {
    Vector(u32),
    Scalar(u32),
    Constant(u64),
}

impl Input {
    pub(super) fn decode(
        src: u32,
        wide: bool,
        signed: bool,
        literal: Option<u32>,
        scalar: &[bool; 128],
        vector: &[bool; 256],
    ) -> Res<Self> {
        let count = 1 + usize::from(wide);
        match src {
            256..=511 => {
                let reg = (src - 256) as usize;
                if vector
                    .get(reg..reg + count)
                    .is_none_or(|pair| pair.contains(&false))
                {
                    return stop("undefined integer vector compare source");
                }
                Ok(Self::Vector(src - 256))
            }
            0..=103 | 106..=107 | 124 | 126..=127 => {
                if (wide && (!src.is_multiple_of(2) || src == 124))
                    || scalar[src as usize..src as usize + count].contains(&false)
                {
                    return stop("undefined or unaligned scalar compare source");
                }
                Ok(Self::Scalar(src))
            }
            128..=192 => Ok(Self::Constant((src - 128).into())),
            193..=208 => Ok(Self::Constant(192u64.wrapping_sub(src.into()))),
            240..=247 => {
                let x = [0.5f64, -0.5, 1., -1., 2., -2., 4., -4.][(src - 240) as usize];
                Ok(Self::Constant(if wide {
                    x.to_bits()
                } else {
                    u64::from((x as f32).to_bits())
                }))
            }
            255 => {
                let Some(bits) = literal else {
                    return stop("missing or forbidden compare literal");
                };
                Ok(Self::Constant(if signed {
                    bits as i32 as u64
                } else {
                    bits.into()
                }))
            }
            _ => stop("unsupported integer selector"),
        }
    }

    pub(super) fn load(self, t: &mut Tx, lane: u32, wide: bool) -> u32 {
        let mut word = |index| match self {
            Self::Vector(n) => t.vreg(n + index, lane),
            Self::Scalar(n) => t.sreg(n + index),
            Self::Constant(bits) => t.cu((bits >> (index * 32)) as u32),
        };
        let low = word(0);
        if !wide {
            return low;
        }
        let high = word(1);
        t.pair(low, high)
    }
}

pub(super) fn integer(
    t: &mut Tx,
    word: u32,
    extra: Option<u32>,
    scalar: &[bool; 128],
    vector: &[bool; 256],
) -> Res<usize> {
    let long = word >> 26 == 0x34;
    let code = word >> 17 & 255;
    let wide = code & 32 != 0;
    let signed = code & 64 == 0;
    let (dst, a, b, literal) = if long {
        let Some(args) = extra else {
            return stop("truncated integer VOP3 compare");
        };
        let dst = word & 255;
        if word & 0x1ff00 != 0
            || args >> 18 != 0
            || !dst.is_multiple_of(2)
            || !matches!(dst, 0..=102 | VCC_LO | EXEC_LO)
        {
            return stop("invalid integer VOP3 compare");
        }
        (dst, args & 511, args >> 9, None)
    } else {
        (VCC_LO, word & 511, 256 + ((word >> 9) & 255), extra)
    };
    let x = Input::decode(a, wide, signed, literal, scalar, vector)?;
    let y = Input::decode(b, wide, signed, None, scalar, vector)?;
    if matches!((x, y), (Input::Scalar(_), Input::Scalar(_))) && a != b {
        return stop("multiple scalar compare sources");
    }
    let exec = t.sreg(EXEC_LO);
    let low = t.var(0);
    let high = t.var(0);
    let zero = t.cu(0);
    t.lanes(exec, |t, lane| {
        let bit = match code & 7 {
            0 => t.m.c_bool(false),
            7 => t.m.c_bool(true),
            pred => {
                let lhs = x.load(t, lane, wide);
                let rhs = y.load(t, lane, wide);
                let name = ["LT", "EQ", "LE", "GT", "LG", "GE"][pred as usize - 1];
                t.test(
                    crate::lower::cmp_op(name, signed).expect("integer predicate"),
                    lhs,
                    rhs,
                )
            }
        };
        t.accumulate_bit(low, Some(high), zero, lane, bit);
        Ok(())
    })?;
    for (i, reg) in [(0, low), (1, high)] {
        let value = t.ld(reg);
        t.set_sreg(dst + i, value);
        t.set_sreg(EXEC_LO + i, value);
    }
    Ok(dst as usize)
}
