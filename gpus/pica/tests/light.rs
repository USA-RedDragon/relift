//! Known answers for fragment lighting: register writes decoded by
//! `regs`, the compute form run on relift-gpu-spvi and checked against
//! `frag::eval`, with expected colours worked by hand from README.md
//! ("Fragment lighting"); random lighting states against `eval`; and
//! `spirv-val` on lit fragment forms.

mod fragkat;

use fragkat::{module, run, run_module, spirv_val};
use relift_gpu_pica::frag::{self, Config, Inputs, Outputs, Stage, func, src};
use relift_gpu_pica::light::{self, LightConfig, input};
use relift_gpu_pica::regs::{Regs, id};

const H1: u16 = 0x3c00;
const H3: u16 = 0x4200;
const H4: u16 = 0x4400;
const HM1: u16 = 0xbc00;

fn rgb(r: u32, g: u32, b: u32) -> u32 {
    b | g << 10 | r << 20
}

/// Lighting on with one light (id 0), every table disabled, inputs used
/// as is (citro3d's defaults), and light 0 directional along +z with
/// diffuse (200, 100, 50).
fn base() -> Regs {
    let mut r = Regs::default();
    w(&mut r, id::LIGHTING_ENABLE0, 1);
    w(&mut r, id::LIGHTING_ENABLE1, 0);
    w(&mut r, id::LIGHTING_NUM_LIGHTS, 0);
    w(&mut r, id::LIGHTING_CONFIG0, 4 << 8 | 1 << 31);
    w(&mut r, id::LIGHTING_CONFIG1, !0);
    w(&mut r, id::LIGHTING_LUTINPUT_ABS, 0x0222_2222);
    w(&mut r, id::LIGHTING_LIGHT_PERMUTATION, 0);
    light(&mut r, 0, [0, 0, H1], true);
    w(&mut r, id::LIGHT + 2, rgb(200, 100, 50));
    r
}

fn w(r: &mut Regs, reg: u16, v: u32) {
    r.write(reg, v, 15);
}

fn light(r: &mut Regs, n: u16, p: [u16; 3], directional: bool) {
    let b = id::LIGHT + 0x10 * n;
    w(r, b + 4, u32::from(p[0]) | u32::from(p[1]) << 16);
    w(r, b + 5, u32::from(p[2]));
    let c = r.get(b + 9) & !1 | u32::from(directional);
    w(r, b + 9, c);
}

fn config_bit(r: &mut Regs, reg: u16, bit: u32, on: bool) {
    let v = r.get(reg) & !(1 << bit) | u32::from(on) << bit;
    w(r, reg, v);
}

/// Enables table slot `k` (D0 0, D1 1, FR 3, RB 4, RG 5, RR 6) with input
/// `sel`, used as is (`raw`) or as its absolute value.
fn table(r: &mut Regs, k: u32, sel: u8, raw: bool) {
    if k != 2 {
        config_bit(r, id::LIGHTING_CONFIG1, 16 + k, false);
    }
    let s = r.get(id::LIGHTING_LUTINPUT_SELECT) & !(7 << (4 * k)) | u32::from(sel) << (4 * k);
    w(r, id::LIGHTING_LUTINPUT_SELECT, s);
    config_bit(r, id::LIGHTING_LUTINPUT_ABS, 4 * k + 1, raw);
}

fn env(r: &mut Regs, e: u32) {
    let v = r.get(id::LIGHTING_CONFIG0) & !(15 << 4) | e << 4;
    w(r, id::LIGHTING_CONFIG0, v);
}

/// An entry: value in 1/4096, signed difference in 1/2048.
fn entry(value: u32, diff: i32) -> u32 {
    let m = diff.unsigned_abs() & 0x7ff;
    value | m << 12 | u32::from(diff < 0) << 23
}

fn lut(r: &mut Regs, t: u32, i: u32, v: u32) {
    w(r, id::LIGHTING_LUT_INDEX, t << 8 | i);
    w(r, id::LIGHTING_LUT_DATA, v);
}

fn pass() -> Stage {
    Stage {
        rgb_src: [src::PREVIOUS; 3],
        alpha_src: [src::PREVIOUS; 3],
        ..Stage::default()
    }
}

/// The state of `r` with stage 0 adding the fragment primary and
/// secondary colours.
fn config(r: &Regs) -> (Config, Vec<u32>) {
    let s = r.frag();
    let mut c = Config::of(&s);
    c.stages = [pass(); 6];
    c.stages[0] = Stage {
        rgb_src: [src::FRAG_PRIMARY, src::FRAG_SECONDARY, src::PREVIOUS],
        alpha_src: [src::FRAG_PRIMARY, src::FRAG_SECONDARY, src::PREVIOUS],
        rgb_func: func::REPLACE,
        alpha_func: func::REPLACE,
        ..Stage::default()
    };
    (c, frag::data(&s))
}

fn lit(r: &Regs, quat: [f32; 4], view: [f32; 3], tex: [[u8; 4]; 4]) -> Outputs {
    let (c, d) = config(r);
    let mut i = Inputs {
        quat,
        view,
        ..Inputs::default()
    };
    i.colors[3..7].copy_from_slice(&tex);
    let o = run(&c, &d, &i);
    assert_eq!(o.stages[0], o.light[0], "stage 0 reads the primary colour");
    spirv_val(&frag::shader(&c).expect("lit fragment form"));
    o
}

const ID: [f32; 4] = [0.0, 0.0, 0.0, 1.0];
const Z: [f32; 3] = [0.0, 0.0, 1.0];

fn simple(r: &Regs) -> [[u8; 4]; 2] {
    lit(r, ID, Z, [[0; 4]; 4]).light
}

/// One directional light along the normal: primary = diffuse, secondary
/// 0 (specular colours 0), alphas 255 without Fresnel. Along (0, 3, 4)
/// N·L = 0.8: 160, 80, 40.
#[test]
fn diffuse() {
    let mut r = base();
    assert_eq!(simple(&r), [[200, 100, 50, 255], [0, 0, 0, 255]]);
    light(&mut r, 0, [0, H3, H4], true);
    assert_eq!(simple(&r)[0], [160, 80, 40, 255]);
}

/// Light from behind: N·L = −1 clamps to 0, leaving the light's ambient
/// (10, 20, 30) plus the scene ambient (5, 5, 5); two-sided diffuse uses
/// |N·L| = 1.
#[test]
fn ambient_and_two_sided() {
    let mut r = base();
    light(&mut r, 0, [0, 0, HM1], true);
    w(&mut r, id::LIGHT + 3, rgb(10, 20, 30));
    w(&mut r, id::LIGHTING_AMBIENT, rgb(5, 5, 5));
    assert_eq!(simple(&r)[0], [15, 25, 35, 255]);
    config_bit(&mut r, id::LIGHT + 9, 1, true);
    assert_eq!(simple(&r)[0], [215, 125, 85, 255]);
}

/// Positional light at (0, 0, 3) seen from a fragment at (0, 0, −1)
/// (view (0, 0, 1)): L = (0, 0, 4)/4.
#[test]
fn positional() {
    let mut r = base();
    light(&mut r, 0, [0, 0, H3], false);
    assert_eq!(simple(&r)[0], [200, 100, 50, 255]);
}

/// D0 on N·V (view (0, 3, 4), N·V = 0.8) into specular0 = 255. Signed:
/// 128·0.8 = 102.4, entry 102 (0.5, +0.25) at 0.4 → 0.6 → 153. Absolute
/// with 4x: 256·0.8 = 204.8, entry 204 (0.25, −0.125) at 0.8 → 0.15,
/// 4x → 0.6 → 153. N·V = −0.8 signed: −102.4, entry −103 (index 153,
/// 0.125, +0.125) at 0.6 → 0.2 → 51.
#[test]
fn lut_interpolation() {
    let mut r = base();
    env(&mut r, 0);
    w(&mut r, id::LIGHT, rgb(255, 255, 255));
    table(&mut r, 0, input::NV, true);
    lut(&mut r, 0, 102, entry(0x800, 0x200));
    lut(&mut r, 0, 204, entry(0x400, -0x100));
    lut(&mut r, 0, 153, entry(0x200, 0x100));
    let o = lit(&r, ID, [0.0, 3.0, 4.0], [[0; 4]; 4]);
    assert_eq!(o.light[1], [153, 153, 153, 255]);
    table(&mut r, 0, input::NV, false);
    w(&mut r, id::LIGHTING_LUTINPUT_SCALE, 2);
    let o = lit(&r, ID, [0.0, 3.0, 4.0], [[0; 4]; 4]);
    assert_eq!(o.light[1], [153, 153, 153, 255]);
    table(&mut r, 0, input::NV, true);
    w(&mut r, id::LIGHTING_LUTINPUT_SCALE, 0);
    let o = lit(&r, ID, [0.0, -3.0, -4.0], [[0; 4]; 4]);
    assert_eq!(o.light[1], [51, 51, 51, 255]);
}

/// A table that is not available in the light environment reads 1.0: D1
/// in configuration 0, with specular1 = (40, 80, 120) and RR off.
#[test]
fn unavailable_table() {
    let mut r = base();
    env(&mut r, 0);
    w(&mut r, id::LIGHT + 1, rgb(40, 80, 120));
    table(&mut r, 1, input::NV, true);
    assert_eq!(simple(&r)[1], [40, 80, 120, 255]);
}

/// Spot: stored direction (0, 0, 1) (the negated spot direction), the
/// light along (0, 3, 4): −L·P = 0.8, entry 102 of light 0's SP table
/// (0.25, 0) → 0.25 · (160, 80, 40) = (40, 20, 10). The spot table of a
/// light whose CONFIG1 spot bit is set is not used.
#[test]
fn spot() {
    let mut r = base();
    env(&mut r, 0);
    light(&mut r, 0, [0, H3, H4], true);
    w(&mut r, id::LIGHT + 7, 0x800);
    table(&mut r, 2, input::SP, true);
    lut(&mut r, 8, 102, entry(0x400, 0));
    config_bit(&mut r, id::LIGHTING_CONFIG1, 8, true);
    assert_eq!(simple(&r)[0], [160, 80, 40, 255]);
    config_bit(&mut r, id::LIGHTING_CONFIG1, 8, false);
    assert_eq!(simple(&r)[0], [40, 20, 10, 255]);
}

/// Distance attenuation: positional light at (0, 0, 3), distance 4, bias
/// 2^-9, scale 0.125: x = 0.501953125, 256 x = 128.5, entry 128 (0.5,
/// +0.5) at 0.5 → 0.75 → (150, 75, 38). A directional light ignores it.
#[test]
fn distance_attenuation() {
    let mut r = base();
    light(&mut r, 0, [0, 0, H3], false);
    assert_eq!(light::f20(0x3c000), 0.125);
    assert_eq!(light::f20(0x36000), 2f32.powi(-9));
    w(&mut r, id::LIGHT + 10, 0x36000);
    w(&mut r, id::LIGHT + 11, 0x3c000);
    lut(&mut r, 16, 128, entry(0x800, 0x400));
    config_bit(&mut r, id::LIGHTING_CONFIG1, 24, false);
    assert_eq!(simple(&r)[0], [150, 75, 38, 255]);
    light(&mut r, 0, [0, 0, H1], true);
    assert_eq!(simple(&r)[0], [200, 100, 50, 255]);
}

/// Fresnel (configuration 1 has FR): FR on N·V = 1 signed, entry 127
/// (0.25, +0.5) at fraction 1.0 → 0.75 → 191 into both alphas
/// (selector 3), or the primary only (selector 1).
#[test]
fn fresnel() {
    let mut r = base();
    env(&mut r, 1);
    table(&mut r, 3, input::NV, true);
    lut(&mut r, 3, 127, entry(0x400, 0x400));
    config_bit(&mut r, id::LIGHTING_CONFIG0, 2, true);
    config_bit(&mut r, id::LIGHTING_CONFIG0, 3, true);
    let l = simple(&r);
    assert_eq!((l[0][3], l[1][3]), (191, 191));
    config_bit(&mut r, id::LIGHTING_CONFIG0, 3, false);
    let l = simple(&r);
    assert_eq!((l[0][3], l[1][3]), (191, 255));
}

/// Reflection: in configuration 0 only RR exists, so it serves R, G and
/// B: RR on N·V = 1, entry 127 (0.5, 0) → specular1 255 · 0.5 = 127.5 →
/// 128 per channel. In configuration 8 RG is its own table (entry 127 =
/// 0.25 → 64) while RB, disabled, again takes RR's value.
#[test]
fn reflection() {
    let mut r = base();
    env(&mut r, 0);
    w(&mut r, id::LIGHT + 1, rgb(255, 255, 255));
    table(&mut r, 6, input::NV, true);
    lut(&mut r, 6, 127, entry(0x800, 0));
    lut(&mut r, 5, 127, entry(0x400, 0));
    assert_eq!(simple(&r)[1], [128, 128, 128, 255]);
    env(&mut r, 8);
    table(&mut r, 5, input::NV, true);
    assert_eq!(simple(&r)[1], [128, 64, 128, 255]);
}

/// Clamp highlights: light from behind with specular0 255 (D0 off reads
/// 1.0): the secondary colour is 255 without the clamp and 0 with it.
/// The geometric factor N·L / (L·H)² is 1 for L = V = N.
#[test]
fn clamp_highlights_and_geometric() {
    let mut r = base();
    w(&mut r, id::LIGHT, rgb(255, 255, 255));
    light(&mut r, 0, [0, 0, HM1], true);
    assert_eq!(simple(&r)[1], [255, 255, 255, 255]);
    config_bit(&mut r, id::LIGHTING_CONFIG0, 27, true);
    assert_eq!(simple(&r)[1], [0, 0, 0, 255]);
    light(&mut r, 0, [0, 0, H1], true);
    config_bit(&mut r, id::LIGHT + 9, 2, true);
    assert_eq!(simple(&r)[1], [255, 255, 255, 255]);
    light(&mut r, 0, [0, H1, 0], true);
    assert_eq!(simple(&r)[1], [0, 0, 0, 255]);
}

/// Bump map from texture 0 = (255, 128, 128): perturbation (1, 1/255, z)
/// with z recomputed as sqrt(max(0, 1 − x² − y²)) = 0, so the normal
/// turns to +x and a light along +x gives the full diffuse; without bump
/// mapping N·L = 0.
#[test]
fn bump_map() {
    let mut r = base();
    light(&mut r, 0, [H1, 0, 0], true);
    let tex = [[255, 128, 128, 255], [0; 4], [0; 4], [0; 4]];
    assert_eq!(lit(&r, ID, Z, tex).light[0], [0, 0, 0, 255]);
    let c0 = r.get(id::LIGHTING_CONFIG0) | 1 << 28;
    w(&mut r, id::LIGHTING_CONFIG0, c0);
    assert_eq!(lit(&r, ID, Z, tex).light[0], [200, 100, 50, 255]);
}

/// cos φ with D0 on it (configuration 0): V = (0.6, 0, 0.8), L = N: H
/// lies in the x-z plane, so cos φ = 1, entry 127 (0.5, 0) → 128. A
/// tangent map of (128, 255, 128) turns T to about +y: cos φ ≈ 0.0039,
/// signed index 0 (1/16, 0) → 16.
#[test]
fn cos_phi_and_tangent_map() {
    let mut r = base();
    env(&mut r, 0);
    w(&mut r, id::LIGHT, rgb(255, 255, 255));
    table(&mut r, 0, input::CP, true);
    lut(&mut r, 0, 127, entry(0x800, 0));
    lut(&mut r, 0, 0, entry(0x100, 0));
    let tex = [[128, 255, 128, 255], [0; 4], [0; 4], [0; 4]];
    let v = [3.0, 0.0, 4.0];
    assert_eq!(lit(&r, ID, v, tex).light[1], [128, 128, 128, 255]);
    let c0 = r.get(id::LIGHTING_CONFIG0) | 2 << 28;
    w(&mut r, id::LIGHTING_CONFIG0, c0);
    assert_eq!(lit(&r, ID, v, tex).light[1], [16, 16, 16, 255]);
}

/// Shadow attenuation from texture 1 = 128 on the primary colour of a
/// diffuse 255 light: 128 (inverted: 127); alpha via bit 19 with
/// texture alpha 51: 51.
#[test]
fn shadow() {
    let mut r = base();
    w(&mut r, id::LIGHT + 2, rgb(255, 255, 255));
    let c0 = r.get(id::LIGHTING_CONFIG0) | 1 | 1 << 16 | 1 << 24;
    w(&mut r, id::LIGHTING_CONFIG0, c0);
    config_bit(&mut r, id::LIGHTING_CONFIG1, 0, false);
    let tex = [[0; 4], [128, 128, 128, 51], [0; 4], [0; 4]];
    assert_eq!(lit(&r, ID, Z, tex).light[0], [128, 128, 128, 255]);
    config_bit(&mut r, id::LIGHTING_CONFIG0, 18, true);
    assert_eq!(lit(&r, ID, Z, tex).light[0], [127, 127, 127, 255]);
    config_bit(&mut r, id::LIGHTING_CONFIG0, 18, false);
    config_bit(&mut r, id::LIGHTING_CONFIG0, 19, true);
    assert_eq!(lit(&r, ID, Z, tex).light[0][3], 51);
    config_bit(&mut r, id::LIGHTING_CONFIG1, 0, true);
    assert_eq!(lit(&r, ID, Z, tex).light[0], [255, 255, 255, 51]);
}

/// Two lights through the permutation (ids 3 and 5): their diffuse
/// colours add; light 5's spot table (SP5) applies to it alone.
#[test]
fn permutation() {
    let mut r = base();
    w(&mut r, id::LIGHT + 2, 0);
    w(&mut r, id::LIGHTING_NUM_LIGHTS, 1);
    w(&mut r, id::LIGHTING_LIGHT_PERMUTATION, 3 | 5 << 4);
    for (n, c) in [(3, rgb(100, 0, 0)), (5, rgb(0, 100, 0))] {
        light(&mut r, n, [0, 0, H1], true);
        w(&mut r, id::LIGHT + 0x10 * n + 2, c);
    }
    assert_eq!(simple(&r)[0], [100, 100, 0, 255]);
    env(&mut r, 0);
    table(&mut r, 2, input::LN, true);
    lut(&mut r, 8 + 5, 127, entry(0x800, 0));
    lut(&mut r, 8 + 3, 127, entry(0x100, 0));
    config_bit(&mut r, id::LIGHTING_CONFIG1, 8 + 5, false);
    assert_eq!(simple(&r)[0], [100, 50, 0, 255]);
    let s = r.frag();
    let c = LightConfig::of(&s.lighting);
    assert_eq!(c.num, 2);
    assert!(c.slots[1].spot && !c.slots[0].spot);
}

/// A non-identity quaternion: a half turn about x (x = 1, w = 0) flips
/// the normal to −z; a light along −z then gives the full diffuse, and
/// the quaternion's length does not matter (it is normalized).
#[test]
fn quaternion() {
    let mut r = base();
    light(&mut r, 0, [0, 0, HM1], true);
    let q = [2.0, 0.0, 0.0, 0.0];
    assert_eq!(lit(&r, q, Z, [[0; 4]; 4]).light[0], [200, 100, 50, 255]);
}

/// The lighting feeds the combiners: stage 0 adds the primary (200, 100,
/// 50) and secondary (specular0 = (10, 20, 30)) colours.
#[test]
fn combiner_sources() {
    let r = {
        let mut r = base();
        w(&mut r, id::LIGHT, rgb(10, 20, 30));
        r
    };
    let (mut c, d) = config(&r);
    c.stages[0].rgb_func = func::ADD;
    let i = Inputs {
        quat: ID,
        view: Z,
        ..Inputs::default()
    };
    let o = run(&c, &d, &i);
    assert_eq!(o.light, [[200, 100, 50, 255], [10, 20, 30, 255]]);
    assert_eq!(&o.color[..3], &[210, 120, 80]);
}

struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u32 {
        self.0 = self
            .0
            .wrapping_mul(6_364_136_223_846_793_005)
            .wrapping_add(1_442_695_040_888_963_407);
        (self.0 >> 33) as u32
    }

    fn f(&mut self, lo: f32, hi: f32) -> f32 {
        lo + (hi - lo) * (self.next() % 10_000) as f32 / 10_000.0
    }
}

/// Random lighting registers and inputs: the compute form equals `eval`.
#[test]
fn random_states() {
    let mut g = Rng(0x5eed_1157);
    let envs = [0u32, 1, 2, 3, 4, 5, 6, 8];
    for _ in 0..24 {
        let mut r = base();
        let n = g.next() % 8;
        w(&mut r, id::LIGHTING_NUM_LIGHTS, n);
        w(
            &mut r,
            id::LIGHTING_LIGHT_PERMUTATION,
            g.next() & 0x7777_7777,
        );
        let mut c0 = g.next() & (1 | 15 << 16 | 3 << 22 | 3 << 24 | 1 << 27 | 1 << 30) | 1 << 31;
        c0 |= (g.next() % 3) << 28 | (g.next() & 3) << 2;
        c0 |= envs[(g.next() % 8) as usize] << 4;
        w(&mut r, id::LIGHTING_CONFIG0, c0);
        w(&mut r, id::LIGHTING_CONFIG1, g.next());
        w(&mut r, id::LIGHTING_LUTINPUT_ABS, g.next());
        let mut sel = 0;
        for k in 0..7 {
            sel |= (g.next() % 6) << (4 * k);
        }
        w(&mut r, id::LIGHTING_LUTINPUT_SELECT, sel);
        w(&mut r, id::LIGHTING_LUTINPUT_SCALE, g.next() & 0x0777_7777);
        w(&mut r, id::LIGHTING_AMBIENT, g.next() & 0x0ff3_fcff);
        for l in 0..8u16 {
            let b = id::LIGHT + 0x10 * l;
            for k in 0..4 {
                w(&mut r, b + k, g.next() & 0x0ff3_fcff);
            }
            let h = |g: &mut Rng| u32::from(HALVES[(g.next() % 10) as usize]);
            let xy = h(&mut g) | h(&mut g) << 16;
            w(&mut r, b + 4, xy);
            w(&mut r, b + 5, h(&mut g));
            w(&mut r, b + 6, g.next() & 0x1fff_1fff);
            w(&mut r, b + 7, g.next() & 0x1fff);
            w(&mut r, b + 9, g.next() & 15);
            w(&mut r, b + 10, 0x3c000 | g.next() & 0xfff);
            w(&mut r, b + 11, 0x3a000 | g.next() & 0xfff);
        }
        for t in [0u32, 1, 3, 4, 5, 6, 8, 9, 10, 11, 12, 13, 14, 15] {
            w(&mut r, id::LIGHTING_LUT_INDEX, t << 8);
            for _ in 0..256 {
                w(&mut r, id::LIGHTING_LUT_DATA, g.next() & 0xff_ffff);
            }
        }
        for t in 16..24u32 {
            w(&mut r, id::LIGHTING_LUT_INDEX, t << 8);
            for _ in 0..256 {
                w(&mut r, id::LIGHTING_LUT_DATA, g.next() & 0xff_ffff);
            }
        }
        let (c, d) = config(&r);
        let m = module(&c);
        spirv_val(&frag::shader(&c).expect("lit fragment form"));
        for _ in 0..6 {
            let mut i = Inputs {
                quat: [0, 1, 2, 3].map(|_| g.f(-1.0, 1.0)),
                view: [0, 1, 2].map(|_| g.f(-3.0, 3.0)),
                ..Inputs::default()
            };
            for c in &mut i.colors[3..7] {
                *c = [0; 4].map(|_: u8| g.next() as u8);
            }
            let o = run_module(&m, &d, &i);
            assert_eq!(o, frag::eval(&c, &d, &i), "{:?}", c.light);
        }
    }
}

/// Half-precision light coordinates: 1, 3, 4, −1, 0.5, −0.5, 1.5, −2,
/// 0.333 and 0.
const HALVES: [u16; 10] = [H1, H3, H4, HM1, 0x3800, 0xb800, 0x3e00, 0xc000, 0x3555, 0];

/// The float1.5.10 decoder on the values above.
#[test]
fn half_values() {
    let v = HALVES.map(light::half);
    assert_eq!(&v[..8], &[1.0, 3.0, 4.0, -1.0, 0.5, -0.5, 1.5, -2.0]);
    assert!((v[8] - 0.333).abs() < 1e-3 && v[9] == 0.0);
    assert_eq!(light::fix13(0x1800), -1.0);
    assert_eq!(light::fix13(0x0800), 1.0);
}
