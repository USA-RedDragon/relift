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

#[inline(always)]
fn logarithm(e: i32, f: u32) -> u32 {
    let index = (f >> (23 - VMX_LOG_BITS)) as usize;
    // All table fractions are multiples of 2^-11. In these units even
    // log2(the smallest subnormal) fits in 20 signed bits, so conversion
    // to binary32 and the normal power-of-two scaling are both exact.
    const FRACTION_BITS: u32 = 23 - VMX_LOG_ZEROS;
    let fixed = (e << FRACTION_BITS) + i32::from(VMX_LOG[index]);
    (fixed as f32 * (1.0 / (1 << FRACTION_BITS) as f32)).to_bits()
}

#[inline(always)]
fn inv_fraction(f: u32) -> u32 {
    let index = (f >> (23 - VMX_INV_BITS)) as usize;
    VMX_INV_MIN[index >> VMX_INV_BLOCK] + u32::from(VMX_INV[index])
}

#[inline(always)]
fn root_fraction(key: u32) -> u32 {
    let key = key as usize;
    VMX_ROOT_MIN[key >> VMX_ROOT_BLOCK] + u32::from(VMX_ROOT[key])
}

#[inline(always)]
pub(super) fn lane(op: u64, x: u32, nj: bool) -> u32 {
    let mag = x & !SIGN;
    match op {
        0 if mag.wrapping_sub(UNIT) < 252 * UNIT => {
            // A single magnitude range check proves both input and output
            // are normal. No rounding or NJ check is needed in that range.
            let exponent = 253 * UNIT - (mag & INF);
            (x & SIGN) | exponent | inv_fraction(mag % UNIT)
        }
        1 if mag.wrapping_sub(UNIT) < INF - UNIT => {
            // The low bit of the biased exponent is adjacent to the
            // fraction prefix. The (odd) bias flips that parity bit.
            let key =
                ((mag >> (23 - VMX_ROOT_BITS)) ^ (1 << VMX_ROOT_BITS)) & ((2 << VMX_ROOT_BITS) - 1);
            let exponent = ((380 * UNIT - (mag & INF)) >> 1) & INF;
            let word = exponent | root_fraction(key);
            if x < SIGN { word } else { INF | (UNIT / 2) }
        }
        2 if mag.wrapping_sub(UNIT) < INF - UNIT => {
            let word = logarithm((mag >> 23) as i32 - 127, mag % UNIT);
            if x < SIGN { word } else { INF | (UNIT / 2) }
        }
        0..=2 => exceptional(op, x, nj),
        _ => power(x),
    }
}

#[cold]
#[inline(never)]
fn exceptional(op: u64, x: u32, nj: bool) -> u32 {
    let sign = x & SIGN;
    let mag = x ^ sign;
    if mag > INF {
        return x | (UNIT / 2);
    }
    if mag == INF {
        return match (op, sign) {
            (0, _) => sign,
            (_, SIGN) => INF | (UNIT / 2),
            (1, _) => 0,
            _ => INF,
        };
    }
    if mag == 0 || (nj && mag < UNIT) {
        return if op == 2 { SIGN | INF } else { sign | INF };
    }
    let (e, f) = if mag < UNIT {
        let shift = mag.leading_zeros() - 8;
        (-126 - shift as i32, (mag << shift) % UNIT)
    } else {
        ((mag >> 23) as i32 - 127, mag % UNIT)
    };
    match op {
        0 => {
            let exponent = 126 - e;
            if exponent >= 255 {
                sign | INF
            } else if exponent > 0 {
                pack(sign, exponent, inv_fraction(f), 0)
            } else if nj {
                sign
            } else {
                pack(sign, 0, inv_fraction(f), (1 - exponent) as u32)
            }
        }
        _ if sign != 0 => INF | (UNIT / 2),
        1 => {
            let key = ((e as u32 & 1) << VMX_ROOT_BITS) | (f >> (23 - VMX_ROOT_BITS));
            pack(0, 126 - (e >> 1), root_fraction(key), 0)
        }
        _ => logarithm(e, f),
    }
}
