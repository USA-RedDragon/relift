//! Bit-level PowerPC reciprocal estimates. See `cpus/ppc/SPEC.md`.

#[path = "estimate_data.rs"]
mod data;

const HIDDEN32: u32 = 1 << 23;
const HIDDEN64: u64 = 1 << 52;
const XENON_RANGE_STATUS: u128 = 0x10 << 64;

// The caller has excluded zero. A subnormal needs a signed exponent to
// account for every shift needed to restore the implicit leading bit.
fn normalize(exp: i32, frac: u64, width: u32) -> (i32, u64) {
    if exp != 0 {
        return (exp, frac);
    }
    let shift = frac.leading_zeros() - (63 - width);
    (1 - shift as i32, (frac << shift) - (1_u64 << width))
}

fn widen_binary32_magnitude(bits: u32) -> u64 {
    if bits == 0 {
        return 0;
    }
    // These magnitudes are finite. Even the smallest binary32 subnormal is
    // a normal in binary64, so widening needs no rounding or host FP.
    let (exp, frac) = normalize((bits >> 23) as i32, u64::from(bits & (HIDDEN32 - 1)), 23);
    ((exp + 896) as u64) << 52 | frac << 29
}

fn reciprocal_750(exp: i32, frac: u64, ni: bool) -> u32 {
    if exp < 895 {
        return 0x7f7f_ffff;
    }
    if exp >= 1172 || (ni && exp >= 1149) {
        return 0;
    }

    let (base, delta) = data::RES_750[(frac >> 47) as usize];
    let t = ((frac >> 37) & 0x3ff) as i64;
    let fraction = ((base + delta * t) / 2) as u32;
    let exponent = 1149 - exp;
    if exponent > 0 {
        (exponent as u32) << 23 | fraction
    } else {
        // Unlike VMX, 750 reciprocal truncates its binary32 subnormals.
        (HIDDEN32 | fraction) >> (1 - exponent)
    }
}

pub(super) fn scalar(square_root: bool, b: u64, xenon: bool, ni: bool) -> u128 {
    let sign = b & (1 << 63);
    let exp = ((b >> 52) & 0x7ff) as i32;
    let frac = b & (HIDDEN64 - 1);
    if exp == 2047 || (exp == 0 && frac == 0) {
        // The instruction caller handles these classes separately.
        return 0;
    }

    let bits = match (square_root, xenon) {
        (false, false) => sign | widen_binary32_magnitude(reciprocal_750(exp, frac, ni)),
        (false, true) => {
            if !(895..=1148).contains(&exp) {
                return XENON_RANGE_STATUS;
            }
            let fraction = data::RES_XENON[(frac >> 45) as usize];
            sign | ((2045 - exp) as u64) << 52 | u64::from(fraction) << 29
        }
        (true, false) => {
            let (exp, frac) = normalize(exp, frac, 52);
            let row = 16 * exp.rem_euclid(2) as usize + (frac >> 48) as usize;
            let (base, delta) = data::RSQRTE_750[row];
            let t = ((frac >> 37) & 0x7ff) as i64;
            (((3068 - exp) / 2) as u64) << 52 | ((base + delta * t) as u64) << 26
        }
        (true, true) => {
            if exp == 0 {
                return XENON_RANGE_STATUS;
            }
            // Xenon puts the odd-exponent bank first.
            let row = 8 * (1 - exp % 2) as usize + (frac >> 49) as usize;
            (((3068 - exp) / 2) as u64) << 52 | data::RSQRTE_XENON[row] << 32
        }
    };
    u128::from(bits)
}

fn vector_reciprocal_magnitude(exp: i32, frac: u32, nj: bool) -> u32 {
    let exponent = 253 - exp;
    if exponent >= 255 {
        return 0x7f80_0000;
    }
    if nj && exponent <= 0 {
        return 0;
    }

    let (base, decrement) = data::VREFP[(frac >> 18) as usize];
    let fraction = base - decrement * ((frac >> 9) & 0x1ff);
    if exponent > 0 {
        return (exponent as u32) << 23 | fraction;
    }

    // Round in units of the smallest subnormal. The rounded integer can
    // spill into the exponent field, which encodes the smallest normal.
    let shift = 1 - exponent;
    let significand = HIDDEN32 | fraction;
    let units = significand >> shift;
    let midpoint = 1 << (shift - 1);
    let remainder = significand & ((midpoint << 1) - 1);
    units + u32::from(remainder > midpoint || (remainder == midpoint && units & 1 != 0))
}

pub(super) fn vector(square_root: bool, x: u32, nj: bool) -> u32 {
    const INF: u32 = 0x7f80_0000;
    const QNAN: u32 = 0x7fc0_0000;

    let sign = x & (1 << 31);
    let exp = ((x >> 23) & 0xff) as i32;
    let frac = x & (HIDDEN32 - 1);
    if exp == 255 {
        return if frac != 0 {
            x | (1 << 22)
        } else if square_root && sign != 0 {
            QNAN
        } else {
            sign
        };
    }
    if exp == 0 && (frac == 0 || nj) {
        return sign | INF;
    }
    if square_root && sign != 0 {
        return QNAN;
    }

    let (exp, frac) = normalize(exp, u64::from(frac), 23);
    let frac = frac as u32;
    if !square_root {
        return sign | vector_reciprocal_magnitude(exp, frac, nj);
    }

    let row = 16 * exp.rem_euclid(2) as usize + (frac >> 19) as usize;
    let (base, decrement, correction_mask) = data::VRSQRTEFP[row];
    let t = (frac >> 9) & 0x3ff;
    let correction = (correction_mask >> (t % 8)) & 1;
    let fraction = base - (decrement * t) / 4 - correction;
    (((380 - exp) / 2) as u32) << 23 | fraction
}
