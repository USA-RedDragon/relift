//! Binary32 lane estimates. See SPEC.md for the measured domains.
include!("generated_vmx.rs");

const UNIT: u32 = 1 << 23;
const INF: u32 = 255 * UNIT;
const SIGN: u32 = 1 << 31;

/// Pack an exact normalized sample. Only gradual underflow loses bits:
/// choose the nearest multiple of the output spacing, ties to even.
#[inline(always)]
fn pack(sign: u32, exponent: i32, fraction: u32, shift: u32) -> u32 {
    if shift == 0 {
        return sign | ((exponent as u32) << 23) | fraction;
    }
    let sample = UNIT + fraction;
    let spacing = 1 << shift;
    let q = sample / spacing;
    let twice = (sample % spacing) * 2;
    sign | (q + u32::from(twice > spacing || (twice == spacing && !q.is_multiple_of(2))))
}

#[inline]
fn power(x: u32) -> u32 {
    let mag = x & !SIGN;
    if mag >= 134 * UNIT {
        if mag > INF {
            return x | (UNIT / 2);
        }
        return if x < SIGN { INF } else { 0 };
    }
    let distance = (127 + 23 - VMX_EXP_PHASE - (mag >> 23)).min(31);
    let ticks = ((UNIT | (mag % UNIT)) >> distance) as i32;
    let phase = if x < SIGN { ticks } else { -ticks };
    let index =
        ((phase as u32 >> (VMX_EXP_PHASE - VMX_EXP_BITS)) & ((1 << VMX_EXP_BITS) - 1)) as usize;
    let exponent = 127 + (phase >> VMX_EXP_PHASE);
    let word = pack(0, exponent, u32::from(VMX_EXP[index]) << VMX_EXP_ZEROS, 0);
    if exponent < 1 { 0 } else { word }
}

#[inline]
fn logarithm(e: i32, f: u32) -> u32 {
    let index = (f >> (23 - VMX_LOG_BITS)) as usize;
    let fixed = e * UNIT as i32 + (i32::from(VMX_LOG[index]) << VMX_LOG_ZEROS);
    let mag = fixed.unsigned_abs();
    let shift = mag.leading_zeros();
    let frac = (mag.wrapping_shl(shift) >> 8) % UNIT;
    let word = pack((fixed as u32) & SIGN, 135 - shift as i32, frac, 0);
    if mag == 0 { 0 } else { word }
}

#[inline]
pub(super) fn lane(op: u64, x: u32, nj: bool) -> u32 {
    if op >= 3 {
        return power(x);
    }
    let sign = x & SIGN;
    let mag = x ^ sign;
    let mut e = (mag >> 23) as i32 - 127;
    let mut f = mag % UNIT;
    if mag.wrapping_sub(UNIT) >= INF - UNIT {
        if mag > INF {
            return x | (UNIT / 2);
        }
        if mag == 0 || (nj && mag < UNIT) {
            return if op == 2 { SIGN | INF } else { sign | INF };
        }
        if mag == INF {
            return match (op, sign) {
                (0, _) => sign,
                (_, SIGN) => INF | (UNIT / 2),
                (1, _) => 0,
                _ => INF,
            };
        }
        let shift = mag.leading_zeros() - 8;
        e = -126 - shift as i32;
        f = (mag << shift) % UNIT;
    }
    match op {
        0 => {
            let index = (f >> (23 - VMX_INV_BITS)) as usize;
            let fraction = VMX_INV_MIN[index >> VMX_INV_BLOCK] + u32::from(VMX_INV[index]);
            let exponent = 126 - e;
            if (exponent as u32).wrapping_sub(1) >= 254 {
                if exponent >= 255 {
                    return sign | INF;
                }
                if nj {
                    return sign;
                }
                return pack(sign, 0, fraction, (1 - exponent) as u32);
            }
            pack(sign, exponent, fraction, 0)
        }
        1 => {
            let key = (((e as u32 & 1) << VMX_ROOT_BITS) | (f >> (23 - VMX_ROOT_BITS))) as usize;
            let fraction = VMX_ROOT_MIN[key >> VMX_ROOT_BLOCK] + u32::from(VMX_ROOT[key]);
            let word = pack(0, 126 - (e >> 1), fraction, 0);
            if sign == 0 { word } else { INF | (UNIT / 2) }
        }
        _ => {
            let word = logarithm(e, f);
            if sign == 0 { word } else { INF | (UNIT / 2) }
        }
    }
}
