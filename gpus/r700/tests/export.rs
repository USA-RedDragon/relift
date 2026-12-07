//! Known answers for Latte's colour export (src/export.rs): a pixel program
//! exporting its input, translated in KAT form with a converted target and
//! run on the SPIR-V interpreter. Every expected value is [`doc`]: AMD's
//! R6xx/R7xx register guide CB_COLORn_INFO rule (pp. 158-161) worked out in
//! exact rational arithmetic, independent of the translator's integer
//! method.

mod common;

use common::*;
use relift_gpu_r700::ColorExport;
use relift_gpu_r700::export::MANTISSA_BITS;
use relift_gpu_r700::translate::{KAT_OUT, Options, PsInput, Stage, translate};
use std::collections::BTreeMap;

/// GX2InitColorBufferRegs for a 1280x720 RGBA8 UNORM buffer (Cemu's
/// capture): COLOR_8_8_8_8, BLEND_CLAMP, ROUND_BY_HALF, EXPORT_NORM.
const GX2_RGBA8: u32 = 0x0810_0468;
/// CB_COLOR_CONTROL as GX2SetupContextStateEx leaves it (ROP3 copy).
const COPY: u32 = 0x00cc_0000;
const TRUNCATE: u32 = 1 << 25;
const SNORM: u32 = 1 << 12;
const EXPORT_NORM: u32 = 1 << 27;

/// The rule for one component: `floor(clamp(cut(flush(x))) * S + h)`, with
/// `h` 1/2 (ROUND_BY_HALF) or 0 (truncate toward negative). NaN gives 0
/// (relift's choice; the guide is silent).
fn doc(x: u32, n: u32, signed: bool, half: bool, flush: bool, cut: bool) -> u32 {
    let s: i128 = if signed {
        (1 << (n - 1)) - 1
    } else {
        (1 << n) - 1
    };
    let mask = (1u32 << n) - 1;
    let f = x & 0x7f_ffff;
    let e = x >> 23 & 0xff;
    if e == 255 && f != 0 {
        return 0;
    }
    let mut x = x;
    if flush && e < 0x70 {
        x &= 0x8000_0000;
    }
    if cut {
        x &= !((1 << (23 - MANTISSA_BITS)) - 1);
    }
    let neg = x >> 31 == 1;
    // Clamp to [0, 1] or [-1, 1]: a negative UNORM value is 0.
    if neg && !signed {
        return 0;
    }
    // x = num / 2^sh exactly (|x| >= 1 clamped to ±1).
    let (num, sh): (i128, u32) = if x & 0x7fff_ffff >= 0x3f80_0000 {
        (if neg { -1 } else { 1 }, 0)
    } else {
        let e = x >> 23 & 0xff;
        let m = i128::from(x & 0x7f_ffff | if e != 0 { 0x80_0000 } else { 0 });
        (if neg { -m } else { m }, 150 - e.max(1))
    };
    // floor(num * s / 2^sh + h), in halves: floor((2 num s + 2^sh h2) / 2^(sh+1)).
    if sh > 100 {
        // |x * s| < 2^-60: floor(±tiny + h).
        return if !half && num < 0 { mask } else { 0 };
    }
    let h: i128 = if half { 1 << sh } else { 0 };
    let r = (2 * num * s + h).div_euclid(1 << (sh + 1));
    (r as i64 as u32) & mask
}

fn doc_of(x: u32, ce: &ColorExport, c: usize) -> u32 {
    doc(x, ce.bits[c], ce.signed[c], ce.round_half, ce.flush, ce.cut)
}

/// Exports input 0 (R0) to PIX0.
fn program() -> Vec<u32> {
    assemble(&[Cf::Exp {
        ty: 0,
        base: 0,
        gpr: 0,
        swizzle: XYZW,
        burst: 0,
    }])
}

fn options(ce: ColorExport) -> Options {
    let mut o = kat_options(Stage::Pixel);
    o.ps_inputs = vec![PsInput::of(0)];
    o.color_exports = BTreeMap::from([(0, ce)]);
    o
}

/// Runs every value through the translated program, four per run, and
/// checks each channel against [`doc`]; the number of values.
fn check(ce: ColorExport, values: &[u32]) -> usize {
    let w = program();
    let quads: Vec<[u32; 4]> = values
        .chunks(4)
        .map(|c| {
            let mut q = [0; 4];
            q[..c.len()].copy_from_slice(c);
            q
        })
        .collect();
    let inps: Vec<Inputs> = quads
        .iter()
        .map(|&q| Inputs {
            io: vec![(0, q)],
            ..Inputs::default()
        })
        .collect();
    let outs = run_batch(&w, &options(ce), &inps);
    for (q, out) in quads.iter().zip(&outs) {
        for c in 0..4 {
            let want = if ce.bits[c] == 0 {
                0
            } else {
                doc_of(q[c], &ce, c)
            };
            assert_eq!(
                out[KAT_OUT as usize][c],
                want,
                "channel {c} of {:#010x} ({}) under {ce:?}",
                q[c],
                f32::from_bits(q[c])
            );
        }
    }
    values.len()
}

fn f(x: f64) -> u32 {
    (x as f32).to_bits()
}

/// Values around each decision point `t` of an n-bit scale: the floats
/// nearest `t` (±1 and ±2 ulp) and the cut grid around it (the last value
/// cut to the step below `t`, and the steps on both sides), both signs.
fn around(t: f64, out: &mut Vec<u32>) {
    let b = f(t);
    let g = 1u32 << (23 - MANTISSA_BITS);
    let base = b & !(g - 1);
    for v in [
        b.wrapping_sub(2),
        b.wrapping_sub(1),
        b,
        b + 1,
        b + 2,
        base.wrapping_sub(g),
        base.wrapping_sub(1),
        base,
        base + g - 1,
        base + g,
        base + 2 * g,
    ] {
        out.push(v);
        out.push(v | 0x8000_0000);
    }
}

/// Edge values: zeros, ones, past one, infinities, NaNs, max, denormals,
/// and the EXPORT_NORM flush edge (2^-15 and the float below it).
const EDGES: [u32; 24] = [
    0,
    0x8000_0000,
    0x3f80_0000, // 1.0
    0x3f80_0001, // 1.0 + ulp
    0x3f7f_ffff, // 1.0 - ulp
    0x4000_0000, // 2.0
    0xbf80_0000, // -1.0
    0xbf80_0001, // -1.0 - ulp
    0xbf7f_ffff, // -1.0 + ulp
    0x7f80_0000, // +inf
    0xff80_0000, // -inf
    0x7fc0_0000, // NaN
    0xffc0_0000, // -NaN
    0x7f80_0001, // signalling NaN
    0x7f7f_ffff, // max
    0xff7f_ffff, // -max
    0x0000_0001, // smallest denormal
    0x007f_ffff, // largest denormal
    0x8000_0001,
    0x3800_0000, // 2^-15: exponent 0x70, kept
    0x37ff_ffff, // below 2^-15: flushed under EXPORT_NORM
    0xb800_0000,
    0xb7ff_ffff,
    0x3780_0000, // 2^-16
];

/// Every level boundary of an n-bit scale `s`: (k + 1/2)/s for rounding,
/// k/s for truncation, plus the edges.
fn sweep(s: u32, half: bool) -> Vec<u32> {
    let mut v = EDGES.to_vec();
    for k in 0..=s {
        let t = if half {
            (f64::from(k) + 0.5) / f64::from(s)
        } else {
            f64::from(k) / f64::from(s)
        };
        around(t, &mut v);
    }
    v
}

/// GX2's RGBA8 UNORM state: every boundary (k + 1/2)/255 for k = 0..255,
/// ±1 and ±2 ulp and the 12-bit grid around it, and the edges.
#[test]
fn gx2_rgba8_unorm_round_by_half() {
    let ce = ColorExport::of(GX2_RGBA8, COPY, 0).unwrap();
    assert!(ce.cut && ce.round_half && ce.flush && ce.bits == [8; 4]);
    let n = check(ce, &sweep(255, true));
    assert!(n > 5000, "{n}");
}

/// Hand-worked values of the GX2 state, from the guide's text alone.
#[test]
fn gx2_rgba8_known_answers() {
    let ce = ColorExport::of(GX2_RGBA8, COPY, 0).unwrap();
    let cases: &[(u32, u32)] = &[
        (0x3f80_0000, 255), // 1.0
        (0x3f80_0001, 255), // clamped
        (0x7f80_0000, 255), // +inf clamped
        (0xbf80_0000, 0),   // -1.0 clamped
        (0xff80_0000, 0),   // -inf clamped
        (0x7fc0_0000, 0),   // NaN (relift's choice)
        (0x3f00_0000, 128), // 0.5 * 255 = 127.5, + 1/2 -> 128
        (0x3b00_0000, 0),   // 2^-9 * 255 = 0.498, + 1/2 = 0.998 -> 0
        (0x3800_0000, 0),   // 2^-15
        (0x0000_0001, 0),   // denormal
        // 0.5/255 = 0x3b008081 rounds up to 1 without the cut; the cut
        // leaves 0x3b008000 (= 0.0019607544), * 255 = 0.49999237 -> 0.
        (0x3b00_8081, 0),
        // 0x3f7f7f80, 1 ulp above 254.5/255 (* 255 = 254.500008): the
        // cut gives 0x3f7f7800, * 255 = 254.47 -> 254, where the full
        // float gives 255.
        (0x3f7f_7f80, 254),
        (0x3f7f_8000, 255), // on the grid, past 254.5/255
    ];
    for &(x, want) in cases {
        assert_eq!(doc_of(x, &ce, 0), want, "{x:#010x}");
    }
    check(ce, &cases.iter().map(|c| c.0).collect::<Vec<_>>());
}

/// ROUND_TRUNCATE (ROUND_MODE 1): every level k/255, ±1, ±2 ulp.
#[test]
fn unorm8_truncate() {
    let ce = ColorExport::of(GX2_RGBA8 | TRUNCATE, COPY, 0).unwrap();
    assert!(!ce.round_half);
    // 1/255 just below: truncates to 0; at or above (after the cut): 1.
    assert_eq!(doc_of(f(1.0 / 255.0) - 0x800, &ce, 0), 0);
    check(ce, &sweep(255, false));
}

/// SNORM, both round modes: boundaries of the 127 scale, negative values
/// truncating toward negative, -1.0 to -127.
#[test]
fn snorm8() {
    for round in [0, TRUNCATE] {
        let ce = ColorExport::of(GX2_RGBA8 | SNORM | round, COPY, 0).unwrap();
        assert_eq!(ce.scale(0), 127);
        assert_eq!(doc_of(0xbf80_0000, &ce, 0), 0x81); // -1.0 -> -127
        assert_eq!(doc_of(0xff80_0000, &ce, 0), 0x81); // -inf -> -127
        check(ce, &sweep(127, round == 0));
    }
    let tr = ColorExport::of(GX2_RGBA8 | SNORM | TRUNCATE, COPY, 0).unwrap();
    // -0.5/127 truncates toward negative: -1.
    assert_eq!(doc_of(f(-0.5 / 127.0), &tr, 0), 0xff);
}

/// The EXPORT_NORM flush shows in an SNORM truncation: a negative value
/// below 2^-15 becomes 0, at 2^-15 it truncates to -1; without
/// EXPORT_NORM (SOURCE_FORMAT 0) both give -1. A denormal whose bits lie
/// below the 12-bit cut (-2^-149) is -0 after the cut, so 0 either way.
#[test]
fn export_norm_flush() {
    let norm = ColorExport::of(GX2_RGBA8 | SNORM | TRUNCATE, COPY, 0).unwrap();
    let full = ColorExport::of(GX2_RGBA8 & !EXPORT_NORM | SNORM | TRUNCATE, COPY, 0).unwrap();
    assert!(norm.flush && !full.flush);
    assert_eq!(doc_of(0xb7ff_ffff, &norm, 0), 0);
    assert_eq!(doc_of(0xb800_0000, &norm, 0), 0xff);
    assert_eq!(doc_of(0xb7ff_ffff, &full, 0), 0xff);
    assert_eq!(doc_of(0x8000_0800, &full, 0), 0xff);
    assert_eq!(doc_of(0x8000_0001, &full, 0), 0);
    let v = [0xb7ff_ffff, 0xb800_0000, 0x8000_0001, 0x8000_0800];
    check(norm, &v);
    check(full, &v);
}

/// Other widths GX2 binds, with each width's boundaries: COLOR_4_4_4_4,
/// COLOR_5_6_5, COLOR_10_10_10_2 (STD_REV: 2-bit alpha), all UNORM and
/// SNORM, and COLOR_16_16_16_16 with BLEND_FLOAT32 (no cut, the 16-bit scale
/// on the full 24-bit mantissa).
#[test]
fn other_widths() {
    let cases = [
        11 << 2 | 1 << 20 | EXPORT_NORM,
        8 << 2 | 1 << 20 | EXPORT_NORM,
        27 << 2 | 2 << 16 | 1 << 20 | EXPORT_NORM,
        11 << 2 | SNORM | 1 << 20,
        27 << 2 | 2 << 16 | SNORM | 1 << 20 | TRUNCATE,
        31 << 2 | 1 << 20 | 1 << 23,
        31 << 2 | SNORM | 1 << 20 | 1 << 23 | TRUNCATE,
    ];
    for info in cases {
        let ce = ColorExport::of(info, COPY, 0).unwrap();
        let mut v = Vec::new();
        for c in 0..4 {
            if ce.bits[c] == 0 {
                continue;
            }
            let s = ce.scale(c);
            let ks: Vec<u32> = if s < 2000 {
                (0..=s).collect()
            } else {
                (0..=s).step_by(97).chain([s - 1, s]).collect()
            };
            for k in ks {
                let t = (f64::from(k) + if ce.round_half { 0.5 } else { 0.0 }) / f64::from(s);
                around(t, &mut v);
            }
        }
        v.extend(EDGES);
        // Every value through every channel: each quad repeats one value.
        let all: Vec<u32> = v.iter().flat_map(|&x| [x; 4]).collect();
        check(ce, &all);
    }
}

/// Exact ties: x * S = k + 1/2 needs x = (2k + 1) / 2S, a dyadic fraction
/// only when S divides 2k + 1, and S (2^n - 1 or 2^(n-1) - 1) is odd, so
/// the one tie is x = ±1/2. "Add 1/2 lsb and then truncate" sends it up
/// (toward +inf), where round-to-nearest-even would differ for SNORM -1/2:
/// UNORM8 127.5 -> 128, SNORM8 63.5 -> 64, -63.5 -> -63 (even: -64),
/// UNORM10 511.5 -> 512, UNORM4 7.5 -> 8. No other 8-bit boundary's
/// nearest floats land on a tie.
#[test]
fn ties_go_up() {
    for k in 0..255u32 {
        let t = (f64::from(k) + 0.5) / 255.0;
        for x in [f(t) - 1, f(t), f(t) + 1] {
            let v = f64::from(f32::from_bits(x)) * 255.0;
            assert!(v.fract() != 0.5 || x == 0x3f00_0000, "{x:#010x}");
        }
    }
    let unorm = ColorExport::of(GX2_RGBA8, COPY, 0).unwrap();
    let snorm = ColorExport::of(GX2_RGBA8 | SNORM, COPY, 0).unwrap();
    let u10 = ColorExport::of(27 << 2 | 2 << 16 | 1 << 20 | EXPORT_NORM, COPY, 0).unwrap();
    let u4 = ColorExport::of(11 << 2 | 1 << 20 | EXPORT_NORM, COPY, 0).unwrap();
    assert_eq!(doc_of(0x3f00_0000, &unorm, 0), 128);
    assert_eq!(doc_of(0x3f00_0000, &snorm, 0), 64);
    assert_eq!(doc_of(0xbf00_0000, &snorm, 0), 0xc1); // -63
    assert_eq!(doc_of(0x3f00_0000, &u10, 0), 512);
    assert_eq!(doc_of(0x3f00_0000, &u4, 0), 8);
    check(unorm, &[0x3f00_0000, 0xbf00_0000, 0x3eff_ffff, 0x3f00_0001]);
    check(snorm, &[0x3f00_0000, 0xbf00_0000, 0xbeff_ffff, 0xbf00_0001]);
    check(u10, &[0x3f00_0000; 4]);
    check(u4, &[0x3f00_0000; 4]);
}

/// The cut moves some values a level down from round-to-nearest of the
/// full float: count it over the 8-bit boundaries' neighbours.
#[test]
fn the_cut_lowers_values_near_boundaries() {
    let ce = ColorExport::of(GX2_RGBA8, COPY, 0).unwrap();
    let mut lowered = 0;
    for k in 0..255u32 {
        let t = (f64::from(k) + 0.5) / 255.0;
        let x = f(t) + 1;
        let rne = (f64::from(f32::from_bits(x)) * 255.0).round() as u32;
        let ours = doc_of(x, &ce, 0);
        assert!(ours == rne || ours + 1 == rne, "{x:#010x}");
        lowered += usize::from(ours != rne);
    }
    assert!(lowered > 200, "{lowered}");
}

/// The graphics form: a `uvec4` colour output that validates.
#[test]
fn graphics_form_validates() {
    let mut o = options(ColorExport::of(GX2_RGBA8, COPY, 0).unwrap());
    o.kat = false;
    spirv_val(&translate(&relift_gpu_r700::decode(&program()).unwrap(), &o).unwrap());
    o.raw_exports = Some(1);
    spirv_val(&translate(&relift_gpu_r700::decode(&program()).unwrap(), &o).unwrap());
}

/// CB_COLORn_INFO and CB_COLOR_CONTROL to a rule, or the named reason
/// there is none.
#[test]
fn register_states() {
    let e = ColorExport::of(GX2_RGBA8, COPY, 0).unwrap();
    assert_eq!(
        e,
        ColorExport {
            bits: [8; 4],
            signed: [false; 4],
            cut: true,
            round_half: true,
            flush: true,
        }
    );
    // COLOR_10_10_10_2 with STD_REV: comp 0 (2 bits) is alpha.
    let e = ColorExport::of(27 << 2 | 2 << 16 | 1 << 20, COPY, 0).unwrap();
    assert_eq!(e.bits, [10, 10, 10, 2]);
    // COLOR_5_5_5_1 SNORM with STD_REV: the 1-bit alpha stays UNORM.
    let e = ColorExport::of(12 << 2 | SNORM | 2 << 16, COPY, 0).unwrap();
    assert_eq!(
        (e.bits, e.signed),
        ([5, 5, 5, 1], [true, true, true, false])
    );
    // COLOR_8_8 ALT: comp 1 is alpha.
    assert_eq!(
        ColorExport::of(7 << 2 | 1 << 16, COPY, 0).unwrap().bits,
        [8, 0, 0, 8]
    );
    let err = |info, control| ColorExport::of(info, control, 0).unwrap_err();
    assert!(err(GX2_RGBA8 | 6 << 12, COPY).contains("NUMBER_SRGB"));
    assert!(err(GX2_RGBA8 | 4 << 12, COPY).contains("NUMBER_UINT"));
    assert!(err(GX2_RGBA8 | 7 << 12, COPY).contains("NUMBER_FLOAT"));
    assert!(err(GX2_RGBA8 | 1 << 23, COPY).contains("BLEND_FLOAT32 1 with 8-bit"));
    // GX2 never sets BLEND_FLOAT32, so its 16-bit UNORM buffers break the
    // guide's "must".
    assert!(err(5 << 2 | 1 << 20, COPY).contains("BLEND_FLOAT32 0 with 16-bit"));
    assert!(err(GX2_RGBA8 & !(1 << 20), COPY).contains("EXPORT_NORM"));
    assert!(err(GX2_RGBA8 & !EXPORT_NORM | 1 << 22, COPY).contains("BLEND_BYPASS"));
    assert!(err(GX2_RGBA8, COPY | 1 << 8).contains("blending on target 0"));
    assert!(err(GX2_RGBA8, COPY | 4).contains("DITHER_ENABLE"));
    assert!(err(GX2_RGBA8, COPY | 8).contains("DEGAMMA_ENABLE"));
    assert!(err(GX2_RGBA8, COPY | 1).contains("FOG_ENABLE"));
    assert!(err(14 << 2, COPY).contains("FORMAT 14"));
    // Blending on another target, blending bypassed, dither with
    // truncation: defined.
    assert!(ColorExport::of(GX2_RGBA8, COPY | 1 << 9, 0).is_ok());
    assert!(
        ColorExport::of(
            GX2_RGBA8 & !(1 << 20 | EXPORT_NORM) | 1 << 22,
            COPY | 1 << 8,
            0
        )
        .is_ok()
    );
    assert!(ColorExport::of(GX2_RGBA8 | TRUNCATE, COPY | 4, 0).is_ok());
}
