use super::{EXEC_LO, Res, Tx, VCC_LO, op, stop};

#[derive(Clone, Copy)]
pub(super) enum Input {
    Vector(u32),
    Scalar(u32),
    Constant(u64),
    Direct(u32),
    Zero(u32),
    Scc,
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
            Self::Zero(_) | Self::Scc if index != 0 => t.cu(0),
            Self::Zero(reg) => {
                let mask = t.mask_union(reg);
                let set = t.nz(mask);
                t.selk(set, 0, 1)
            }
            Self::Scc => t.scc(),
            Self::Direct(value) => value,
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

pub(super) struct Sources<'a> {
    pub scalar: &'a [bool; 128],
    pub vector: &'a [bool; 256],
    pub scc: bool,
    pub pending_lds: bool,
}

impl Sources<'_> {
    pub(super) fn integer(
        self,
        t: &mut Tx,
        [a, b]: [u32; 2],
        wide: bool,
        signed: bool,
        literal: Option<u32>,
    ) -> Res<[Input; 2]> {
        let Self {
            scalar,
            vector,
            scc,
            pending_lds,
        } = self;
        let operand = |src, bits| match src {
            251 if scalar[106] && scalar[107] => Ok(Input::Zero(VCC_LO)),
            252 => Ok(Input::Zero(EXEC_LO)),
            253 if scc => Ok(Input::Scc),
            _ => Input::decode(src, wide, signed, bits, scalar, vector),
        };
        let x = if a == 254 {
            if wide {
                return stop("64-bit integer compare with LDS_DIRECT");
            }
            if pending_lds {
                return stop("LDS_DIRECT requires S_WAITCNT");
            }
            Input::Direct(super::lds::direct(t)?)
        } else {
            operand(a, literal)?
        };
        let y = operand(b, None)?;
        Ok([x, y])
    }
}

pub(super) fn integer(
    t: &mut Tx,
    word: u32,
    extra: Option<u32>,
    scalar: &[bool; 128],
    vector: &[bool; 256],
    scc: bool,
    pending_lds: bool,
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
    let [x, y] = Sources {
        scalar,
        vector,
        scc,
        pending_lds,
    }
    .integer(t, [a, b], wide, signed, literal)?;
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

pub(super) fn signals(t: &mut Tx, bits: u32, wide: bool, any_nan: bool) -> u32 {
    let (nan, signaling_range) = if wide {
        let mag = t.opk64(op::BITWISE_AND, bits, 0x7fffffffffffffff);
        (
            t.testk64(op::U_GREATER_THAN, mag, 0x7ff0000000000000),
            t.testk64(op::U_LESS_THAN, mag, 0x7ff8000000000000),
        )
    } else {
        let mag = t.opk(op::BITWISE_AND, bits, 0x7fffffff);
        (
            t.testk(op::U_GREATER_THAN, mag, 0x7f800000),
            t.testk(op::U_LESS_THAN, mag, 0x7fc00000),
        )
    };
    if any_nan {
        nan
    } else {
        t.and_b(nan, signaling_range)
    }
}

fn double_key(t: &mut Tx, bits: u32, abs: bool, neg: bool) -> (u32, u32) {
    let sign = 1 << 63;
    let mag = t.opk64(op::BITWISE_AND, bits, sign - 1);
    let nan = t.testk64(op::U_GREATER_THAN, mag, f64::INFINITY.to_bits());
    let mut negative = if abs {
        t.m.c_bool(false)
    } else {
        t.testk64(op::U_GREATER_THAN_EQUAL, bits, sign)
    };
    if neg {
        negative = t.not_b(negative);
    }
    let bias = t.cu64(sign);
    let below = t.op64(op::I_SUB, bias, mag);
    let above = t.op64(op::I_ADD, bias, mag);
    (t.sel64(negative, below, above), nan)
}

pub(super) fn double(t: &mut Tx, bits: [u32; 2], cmp: &super::Compare) -> u32 {
    let [(x, xn), (y, yn)] =
        [0, 1].map(|i| double_key(t, bits[i], cmp.abs & (1 << i) != 0, cmp.neg & (1 << i) != 0));
    let unordered = t.or_b(xn, yn);
    let ordered = t.not_b(unordered);
    let code = cmp.code & 15;
    let pred = if code < 8 { code } else { 15 - code };
    let bit = match pred {
        0 => t.m.c_bool(false),
        7 => ordered,
        _ => {
            let op = [
                op::U_LESS_THAN,
                op::I_EQUAL,
                op::U_LESS_THAN_EQUAL,
                op::U_GREATER_THAN,
                op::I_NOT_EQUAL,
                op::U_GREATER_THAN_EQUAL,
            ][pred as usize - 1];
            let result = t.test(op, x, y);
            t.and_b(ordered, result)
        }
    };
    if code < 8 { bit } else { t.not_b(bit) }
}
