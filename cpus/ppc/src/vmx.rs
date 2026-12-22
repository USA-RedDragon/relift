include!("generated_vmx.rs");

// All kinds above log2 select exp2. Clamp before narrowing the ABI word.
pub(super) fn lane(op: u64, x: u32, nj: bool) -> u32 {
    vmx_lane(x, op.min(3) as u32, nj)
}

const SIGN: u32 = 1 << 31;
const UNIT: u32 = 1 << 23;
const INF: u32 = 0x7f80_0000;
const QUIET: u32 = 1 << 22;

/// Evaluate a VMX estimate on a single binary32 bit pattern.
/// Selectors: 0 reciprocal, 1 reciprocal square root, 2 log2, 3 exp2.
fn vmx_lane(operand: u32, selector: u32, nj: bool) -> u32 {
    let sign = operand & SIGN;
    let magnitude = operand & !SIGN;
    if magnitude > INF {
        return operand | QUIET;
    }
    if magnitude == 0 || (nj && magnitude < UNIT) {
        return match selector {
            0 | 1 => sign | INF,
            2 => SIGN | INF,
            3 => 0x3f80_0000,
            _ => unreachable!(),
        };
    }
    if sign != 0 && matches!(selector, 1 | 2) {
        return INF | QUIET;
    }
    if magnitude == INF {
        return match selector {
            0 => sign,
            1 => 0,
            2 => INF,
            3 if sign != 0 => 0,
            3 => INF,
            _ => unreachable!(),
        };
    }
    let field = (magnitude >> 23) as i32;
    let (e, fraction) = if field == 0 {
        let shift = magnitude.leading_zeros() - 8;
        (-126 - shift as i32, (magnitude << shift) - UNIT)
    } else {
        (field - 127, magnitude & (UNIT - 1))
    };
    // Borrow array constants so unoptimized builds can promote them to
    // static storage instead of copying an entire table per invocation.
    let bits = match selector {
        0 => sign | pack(UNIT + (&SAMPLE_RECIP)[(fraction >> 9) as usize], -24 - e),
        1 => {
            let octave = (e & 1) as usize;
            let index = (octave << 14) | (fraction >> 9) as usize;
            pack(UNIT + (&SAMPLE_ROOT)[index], -24 - e.div_euclid(2))
        }
        2 => {
            let units = e * UNIT as i32 + (&SAMPLE_LOG)[(fraction >> 12) as usize] as i32;
            (units as u32 & SIGN) | pack(units.unsigned_abs(), -23)
        }
        3 => {
            if e >= 7 {
                return if sign == 0 { INF } else { 0 };
            }
            // Truncation is on the magnitude, not the signed value. At
            // e < -15 even the leading bit lies below one phase unit.
            let ticks = if e < -15 {
                0
            } else {
                ((UNIT + fraction) >> (8 - e)) as i32
            };
            let signed = if sign == 0 { ticks } else { -ticks };
            let floor = signed.div_euclid(32768);
            if floor < -126 {
                return 0;
            }
            let phase = signed.rem_euclid(32768) as usize;
            pack(UNIT + (&SAMPLE_EXP)[phase], floor - 23)
        }
        _ => unreachable!(),
    };
    if nj && bits & !SIGN < UNIT {
        bits & SIGN
    } else {
        bits
    }
}

// Encode n * 2^power. Choose the output quantum before rounding, including
// for subnormals; a carry then advances the exponent without a second round.
fn pack(n: u32, power: i32) -> u32 {
    if n == 0 {
        return 0;
    }
    let top = 31 - n.leading_zeros() as i32 + power;
    if top > 127 {
        return INF;
    }
    if top < -150 {
        return 0;
    }
    let scale = top.max(-126);
    let drop = scale - 23 - power;
    let significand = if drop <= 0 {
        n << -drop
    } else {
        let half = 1u64 << (drop - 1);
        let high = u64::from(n) >> drop;
        let low = u64::from(n) & (2 * half - 1);
        high as u32 + u32::from(low > half || (low == half && high & 1 != 0))
    };
    (((scale + 126) as u32) << 23) + significand
}
