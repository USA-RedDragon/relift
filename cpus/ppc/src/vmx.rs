//! Binary32 lane estimates. See SPEC.md for the measured domains.
include!("generated_vmx.rs");

const UNIT: u32 = 1 << 23;
const INF: u32 = 255 * UNIT;
const SIGN: u32 = 1 << 31;

/// Encode sign * n * 2^scale. Round once, directly on the destination
/// lattice, so a carry can cross the subnormal/normal boundary.
fn pack(sign: u32, n: u32, scale: i32, flush: bool) -> u32 {
    if n == 0 {
        return sign;
    }
    let top = n.ilog2() as i32 + scale;
    if top >= 128 {
        return sign | INF;
    }
    if top < -126 && flush {
        return sign;
    }
    let grid = top.max(-126) - 23;
    let shift = grid - scale;
    let rounded = if shift <= 0 {
        n << -shift
    } else {
        let step = 1u64 << shift;
        let q = u64::from(n) / step;
        let twice = 2 * (u64::from(n) % step);
        (q + u64::from(twice > step || (twice == step && q % 2 != 0))) as u32
    };
    sign | (((grid + 149) as u32 * UNIT) + rounded)
}

fn power(sign: u32, significand: u32, e: i32) -> u32 {
    if e >= 7 {
        return if sign == 0 { INF } else { 0 };
    }
    let units = 1i32 << VMX_EXP_BITS;
    let distance = 23 - VMX_EXP_BITS as i32 - e;
    let ticks = significand >> distance.min(31);
    let x = if sign == 0 {
        ticks as i32
    } else {
        -(ticks as i32)
    };
    let phase = x.rem_euclid(units) as usize;
    pack(0, UNIT + VMX_EXP[phase], x.div_euclid(units) - 23, true)
}

pub(super) fn lane(op: u64, x: u32, nj: bool) -> u32 {
    let sign = x & SIGN;
    let mag = x ^ sign;
    if mag > INF {
        return x | (UNIT / 2);
    }
    if mag == 0 || (nj && mag < UNIT) {
        return match op {
            0 | 1 => sign | INF,
            2 => SIGN | INF,
            _ => 127 * UNIT,
        };
    }
    if sign != 0 && matches!(op, 1 | 2) {
        return INF | (UNIT / 2);
    }
    if mag == INF {
        return match op {
            0 | 1 => sign,
            2 => INF,
            _ if sign == 0 => INF,
            _ => 0,
        };
    }
    let (e, m) = if mag < UNIT {
        let shift = 23 - mag.ilog2();
        (-126 - shift as i32, mag << shift)
    } else {
        ((mag >> 23) as i32 - 127, UNIT | (mag % UNIT))
    };
    let prefix = |bits: u32| ((m - UNIT) >> (23 - bits)) as usize;
    match op {
        0 => pack(sign, UNIT + VMX_INV[prefix(VMX_INV_BITS)], -24 - e, nj),
        1 => {
            let octave = e.rem_euclid(2) as usize;
            let key = (octave << VMX_ROOT_BITS) + prefix(VMX_ROOT_BITS);
            pack(0, UNIT + VMX_ROOT[key], -24 - e.div_euclid(2), nj)
        }
        2 => {
            let q = e * UNIT as i32 + VMX_LOG[prefix(VMX_LOG_BITS)] as i32;
            pack((q as u32) & SIGN, q.unsigned_abs(), -23, nj)
        }
        _ => power(sign, m, e),
    }
}
