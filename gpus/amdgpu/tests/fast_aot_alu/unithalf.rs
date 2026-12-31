use super::{OUT, STRIDE, check, fixture, options};

const MAX: u32 = (57 << 25) | (3 << 9) | 249;
const SUB: u32 = (51 << 25) | (1 << 17) | (4 << 9) | 249;
const LOW: u32 = 0x0586_3480;
const HIGH: u32 = 0x0606_1503;
const MIRROR: u32 = LOW | 0x100;
const SIGN: u32 = 0x8000;
const INF: u32 = 0x7c00;

/// Every finite binary16 value is an exact multiple of 2^-24. Even the
/// difference of opposite maxima fits exactly in a double. Search the
/// representable set by distance instead of reproducing the emitter's FMA.
fn value(h: u32) -> f64 {
    let e = (h >> 10) & 31;
    let f = f64::from(h & 1023);
    let mag = match e {
        0 => f * 2.0_f64.powi(-24),
        31 if f == 0.0 => f64::INFINITY,
        31 => f64::NAN,
        _ => (1024.0 + f) * 2.0_f64.powi(e as i32 - 25),
    };
    if h & SIGN == 0 { mag } else { -mag }
}

fn round(x: f64) -> u32 {
    assert!(!x.is_nan());
    let sign = if x.is_sign_negative() { SIGN } else { 0 };
    let x = x.abs();
    if x >= 65520.0 {
        return sign | INF;
    }
    let (mut lo, mut hi) = (0, INF);
    while hi > lo + 1 {
        let mid = u32::midpoint(lo, hi);
        if value(mid) > x {
            hi = mid;
        } else {
            lo = mid;
        }
    }
    let a = x - value(lo);
    let b = value(hi) - x;
    sign | if b < a || (a == b && lo & 1 != 0) {
        hi
    } else {
        lo
    }
}

fn maximum(inline: u32, high: u32) -> u32 {
    let a = if inline <= 192 {
        inline - 128
    } else {
        192_u32.wrapping_sub(inline)
    };
    let x = value(a).max(value(high));
    if x.is_nan() || x <= 0.0 {
        0
    } else {
        round(x.min(1.0))
    }
}

#[test]
fn preserved_words() {
    let code = options()
        .fast_alu_audit(&[MAX, LOW, SUB, HIGH], 1)
        .expect("SDWA half pair");
    let (mut abi, mut want) = fixture(1, 12);
    for (lane, (x, y, m, d)) in super::ACTIVE.into_iter().zip([
        (0x3a00_3c00, 0x3800, 0x3a00, 0x3800),
        (0xbc00_8000, 0, 0, 0x8000),
        (0x7c01_0400, 0x03ff, 0, 1),
        (0x4000_3c01, 0x9000, 0x3c00, 0x3c02),
    ]) {
        for (reg, v) in [(3, x), (4, 0x7e01_0000 | y)] {
            abi[48 + 34 + reg * 66 + lane] = v;
            want[32 + reg * 64 + lane] = v;
        }
        want[32 + lane] = 0xdead_0000 | m;
        want[96 + lane] = d << 16 | (want[96 + lane] & 65535);
    }
    check("unithalf", &code, &abi, &want);
}

/// Cover every inline integer, both alias directions against the original
/// inputs, cancellation, overflow, tie parity, normals and subnormals.
#[test]
fn dense_binary16() {
    let special = [
        (0, SIGN),
        (SIGN, 0),
        (SIGN, SIGN),
        (0, 0),
        (1, 2),
        (0x401, 0x400),
        (0x400, 1),
        (0x3ff, 0x400),
        (0x7bff, 0xfbff),
        (0xfbff, 0x7bff),
        (0x7bff, 0xcc00),
        (0x7bff, 0xcbff),
        (0x3c00, 0x9000),
        (0x3c01, 0x9000),
        (0x3555, 0x3555),
        (0xb555, 0xb555),
        (INF, SIGN | INF),
        (0, INF),
        (SIGN | INF, 0),
    ];
    for inline in 128..=208 {
        let control = LOW & !255 | inline;
        let code = options()
            .fast_alu_audit(
                &[
                    MAX,
                    control,
                    SUB,
                    HIGH,
                    SUB ^ (5 << 17),
                    HIGH,
                    MAX | (2 << 17),
                    control | 0x100,
                    MAX | (3 << 17),
                    control,
                    MAX | (3 << 17),
                    control | 0x100,
                ],
                2,
            )
            .unwrap();
        let (mut abi, mut want) = fixture(2, 12);
        for (wave, row) in abi[48..].as_chunks_mut::<STRIDE>().0.iter_mut().enumerate() {
            let dst = &mut want[16 + wave * OUT..][..OUT];
            row[3..5].fill(u32::MAX);
            dst[11..13].fill(u32::MAX);
            for lane in 0..64 {
                let index = wave * 64 + lane;
                let n = (inline - 128) * 128 + index as u32;
                let finite = |x: u32| (x & SIGN) | ((x & 0x7fff) % INF);
                let (a, b) = special
                    .get(index)
                    .copied()
                    .unwrap_or_else(|| (finite(n * 40503), finite(n * 30107 + 1)));
                let top = match index {
                    0 => 0x7c01,
                    1 => 0xfe55,
                    2 => 0x8000,
                    3 => 1,
                    4 => 0x7c00,
                    5 => 0xfc00,
                    _ => (n * 17713) & 65535,
                };
                let x = top << 16 | a;
                let y = 0x7c01_0000 | b;
                row[34 + 3 * 66 + lane] = x;
                row[34 + 4 * 66 + lane] = y;
                let m = maximum(inline, top);
                let d = round(value(a) - value(b));
                dst[16 + lane] = 0xdead_0000 | m;
                let low = dst[16 + 64 + lane] & 65535;
                dst[16 + 64 + lane] = d << 16 | low;
                let saved = dst[16 + 2 * 64 + lane] & 65535;
                dst[16 + 2 * 64 + lane] = m << 16 | saved;
                dst[16 + 3 * 64 + lane] = m << 16 | m;
                dst[16 + 4 * 64 + lane] = d << 16 | b;
            }
        }
        check(&format!("unithalf-{inline}"), &code, &abi, &want);
    }
}

#[test]
fn exceptional_difference_stops_the_wave() {
    let code = options().fast_alu_audit(&[SUB, HIGH], 1).unwrap();
    let (mut abi, mut want) = fixture(1, 12);
    want[0] = 1 << 11;
    want[2] = 0;
    want[16..].fill(0);
    for (k, (x, y)) in [(0x7e55, 0), (0, 0xfc01), (INF, INF), (0xfc00, 0xfc00)]
        .into_iter()
        .enumerate()
    {
        let lane = super::ACTIVE[k];
        abi[48 + 34 + 3 * 66 + lane] = x;
        abi[48 + 34 + 4 * 66 + lane] = y;
        check(&format!("unithalf-nan-{k}"), &code, &abi, &want);
        abi[48 + 34 + 3 * 66 + lane] = 0;
        abi[48 + 34 + 4 * 66 + lane] = 0;
    }
}

#[test]
fn unguarded_subtract_and_wrong_mode_stop() {
    use relift_gpu_amdgpu::lower::lower_ps5_wave_math;
    use relift_gpu_amdgpu::{Decode, Isa};

    let mut o = options();
    o.compute_sdwa_dx10_clamp = Some(true);
    let program = |op, bits| {
        Isa::Ps5
            .decode_all(&[
                0x7e00_0280,
                0x7e02_0280,
                0x7e06_0280,
                0x7e08_0280,
                op,
                bits,
                0xbf81_0000,
            ])
            .unwrap()
    };
    let err = lower_ps5_wave_math(&program(SUB, HIGH), &o, false).unwrap_err();
    assert!(
        err.to_string().contains("wave SUB half NaN payload"),
        "{err}"
    );
    let p = program(MAX, LOW);
    lower_ps5_wave_math(&p, &o, false).unwrap();
    for key in [None, Some(false)] {
        o.compute_sdwa_dx10_clamp = key;
        let err = lower_ps5_wave_math(&p, &o, false).unwrap_err();
        assert!(err.to_string().contains("wave SDWA half mode"), "{err}");
    }
}

#[test]
fn reject_other_controls() {
    for (op, control, why) in [
        (MAX, LOW, "wave MAX"),
        (MAX, MIRROR, "wave MAX"),
        (SUB, HIGH, "wave SUB"),
    ] {
        let first_bit = if op == MAX { 9 } else { 8 };
        for bit in first_bit..32 {
            let err = options()
                .fast_alu_audit(&[op, control ^ (1 << bit)], 1)
                .unwrap_err();
            assert!(err.to_string().contains(why), "{bit}: {err}");
        }
    }
    for source in [0, 107, 127, 209, 240, 255] {
        let err = options()
            .fast_alu_audit(&[MAX, LOW & !255 | source], 1)
            .unwrap_err();
        assert!(err.to_string().contains("wave MAX inline integer"), "{err}");
    }
}
