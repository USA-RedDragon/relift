//! Known answers for the procedural texture (texture unit 3): every base
//! function, clamp mode, filter, the shift, separate alpha and the noise,
//! with expected texels worked by hand from README.md ("Procedural
//! texture"); the compute form runs on relift-gpu-spvi and is checked
//! against `frag::eval` on every case, and on random states. The
//! registers and tables are written as a command list would.

mod fragkat;

use fragkat::{module, run, run_module};
use relift_gpu_pica::frag::{self, Config, Inputs, Stage, func, src};
use relift_gpu_pica::proctex;
use relift_gpu_pica::regs::{Regs, id};

const NOISE: u32 = 0;
const RGB: u32 = 2;
const ALPHA: u32 = 3;
const COLOR: u32 = 4;
const DIFF: u32 = 5;

fn put_table(r: &mut Regs, t: u32, words: &[u32]) {
    r.write(id::PROCTEX_LUT, t << 8, 0xf);
    for (i, &w) in words.iter().enumerate() {
        r.write(id::PROCTEX_LUT_DATA + (i % 8) as u16, w, 0xf);
    }
}

/// `f(i / 128)` in 128 entries with the forward difference, as citro3d's
/// `ProcTexLut_FromArray` builds them (over 4096).
fn table(f: impl Fn(f32) -> f32) -> Vec<u32> {
    (0..128)
        .map(|i| {
            let cur = (4095.0 * f(i as f32 / 128.0).clamp(0.0, 1.0)) as u32;
            let next = (4095.0 * f((i + 1) as f32 / 128.0).clamp(0.0, 1.0)) as u32;
            cur | (next.wrapping_sub(cur) & 0xfff) << 12
        })
        .collect()
}

/// The exact identity: entry i is 32 i with difference 32, so
/// `map(x) = x` for x in [0, 1].
fn identity() -> Vec<u32> {
    (0..128).map(|i| (32 * i) | (32 << 12)).collect()
}

fn constant(v: u32) -> Vec<u32> {
    vec![v; 128]
}

/// A colour table with citro3d's half differences
/// (`ProcTexColorLut_Write`).
fn colors(r: &mut Regs, at: usize, c: &[[u8; 4]]) {
    let mut col = vec![0u32; 256];
    let mut diff = vec![0u32; 256];
    for (i, v) in c.iter().enumerate() {
        col[at + i] = u32::from_le_bytes(*v);
        if i + 1 < c.len() {
            let d = (0..4).fold(0u32, |a, k| {
                let h = ((i32::from(c[i + 1][k]) - i32::from(v[k])) >> 1) as u32 & 255;
                a | h << (8 * k)
            });
            diff[at + i] = d;
        }
    }
    put_table(r, COLOR, &col);
    put_table(r, DIFF, &diff);
}

/// The four-entry table the function and clamp tests read: entry k is
/// (50 k + 10, 7, 9, 200 + k).
fn four(r: &mut Regs) {
    let c: Vec<[u8; 4]> = (0..4u8).map(|k| [50 * k + 10, 7, 9, 200 + k]).collect();
    colors(r, 0, &c);
}

struct P {
    u_clamp: u32,
    v_clamp: u32,
    rgb: u32,
    alpha: u32,
    separate: bool,
    noise: bool,
    u_shift: u32,
    v_shift: u32,
    filter: u32,
    width: u32,
    offset: u32,
}

impl Default for P {
    fn default() -> P {
        P {
            u_clamp: 1,
            v_clamp: 1,
            rgb: 0,
            alpha: 0,
            separate: false,
            noise: false,
            u_shift: 0,
            v_shift: 0,
            filter: 0,
            width: 4,
            offset: 0,
        }
    }
}

fn regs(p: &P) -> Regs {
    let mut r = Regs::default();
    r.write(id::TEXUNIT_CONFIG, 1 << 10 | 1 << 12, 0xf);
    let p0 = p.u_clamp
        | p.v_clamp << 3
        | p.rgb << 6
        | p.alpha << 10
        | u32::from(p.separate) << 14
        | u32::from(p.noise) << 15
        | p.u_shift << 16
        | p.v_shift << 18;
    r.write(id::PROCTEX, p0, 0xf);
    r.write(id::PROCTEX + 4, p.filter | 0x60 << 3 | p.width << 11, 0xf);
    r.write(id::PROCTEX + 5, p.offset | 0xe0_c080 << 8, 0xf);
    put_table(&mut r, RGB, &identity());
    put_table(&mut r, ALPHA, &identity());
    put_table(&mut r, NOISE, &identity());
    r
}

fn config(r: &Regs) -> Config {
    let mut c = Config::of(&r.frag());
    let s = Stage {
        rgb_src: [src::TEX3; 3],
        alpha_src: [src::TEX3; 3],
        rgb_func: func::REPLACE,
        alpha_func: func::REPLACE,
        ..Stage::default()
    };
    let pass = Stage {
        rgb_src: [src::PREVIOUS; 3],
        alpha_src: [src::PREVIOUS; 3],
        ..Stage::default()
    };
    c.stages = [s, pass, pass, pass, pass, pass];
    c
}

fn texel(r: &Regs, uv: [f32; 2]) -> [u8; 4] {
    let c = config(r);
    assert!(c.tex_enabled[3]);
    let d = frag::data(&r.frag());
    let inp = Inputs {
        uv,
        ..Inputs::default()
    };
    let o = run(&c, &d, &inp).color;
    assert_eq!(o, proctex::texel(&c.proctex, &d, uv));
    o
}

fn entry(k: u8) -> [u8; 4] {
    [50 * k + 10, 7, 9, 200 + k]
}

/// Nearest filter, width 4, clamp to edge, at (u, v) = (0.6, 0.7):
/// U 0.6 → 2.4 → entry 2; U² 0.36 → 1.44 → 1; V 0.7 → 2.8 → 2;
/// V² 0.49 → 1.96 → 1; (U + V) / 2 = 0.65 → 2.6 → 2;
/// (U² + V²) / 2 = 0.425 → 1.7 → 1; sqrt(0.85) = 0.922 → 3.69 → 3;
/// min 0.6 → 2; max 0.7 → 2; rmax ((U + V) / 2 + sqrt(U² + V²)) / 2 =
/// 0.786 → 3.14 → 3.
#[test]
fn functions() {
    let want = [2, 1, 2, 1, 2, 1, 3, 2, 2, 3];
    for (f, &k) in want.iter().enumerate() {
        let mut r = regs(&P {
            rgb: f as u32,
            ..P::default()
        });
        four(&mut r);
        assert_eq!(texel(&r, [0.6, 0.7]), entry(k), "function {f}");
    }
}

/// Functions 10-15 act as U (relift's choice): 0.3 → 1.2 → entry 1.
#[test]
fn undefined_functions() {
    for f in 10..16 {
        let mut r = regs(&P {
            rgb: f,
            ..P::default()
        });
        four(&mut r);
        assert_eq!(texel(&r, [0.3, 0.9]), entry(1), "function {f}");
    }
}

/// Clamp modes on U (function U, width 4; entry = floor(4 u'), at most 3).
#[test]
fn clamp_modes() {
    let cases: [(u32, f32, u8); 13] = [
        (0, 1.5, 0),
        (0, -0.2, 0),
        (0, 0.6, 2),
        (1, 1.5, 3),
        (1, -0.5, 0),
        (2, 2.3, 1),
        (2, -0.85, 0),
        (3, 1.3, 2),
        (3, -0.3, 1),
        (3, 2.6, 2),
        (4, 0.3, 0),
        (4, 1.7, 3),
        (5, 1.5, 3),
    ];
    for (mode, u, k) in cases {
        let mut r = regs(&P {
            u_clamp: mode,
            ..P::default()
        });
        four(&mut r);
        assert_eq!(texel(&r, [u, 0.0]), entry(k), "mode {mode} u {u}");
    }
    let mut r = regs(&P {
        v_clamp: 3,
        rgb: 2,
        ..P::default()
    });
    four(&mut r);
    assert_eq!(texel(&r, [0.0, 1.3]), entry(2), "V mirrored");
}

/// Two entries (100, 20, 0, 255) and (200, 60, 0, 255), half differences
/// (50, 20, 0, 0). Linear at f = 0.25: x = 0.5, 100 + 2·50·0.5 = 150,
/// 20 + 2·20·0.5 = 40; at f = 0.75: entry 1 + 0 = 200. Nearest at 0.25 is
/// entry 0; the mipmap filters act as their level-0 filter (2, 4 nearest;
/// 3, 5 linear).
#[test]
fn filters() {
    for filter in 0..6 {
        let mut r = regs(&P {
            filter,
            width: 2,
            ..P::default()
        });
        colors(&mut r, 0, &[[100, 20, 0, 255], [200, 60, 0, 255]]);
        let linear = filter & 1 != 0;
        let want = if linear {
            [150, 40, 0, 255]
        } else {
            [100, 20, 0, 255]
        };
        assert_eq!(texel(&r, [0.25, 0.0]), want, "filter {filter}");
        assert_eq!(texel(&r, [0.75, 0.0]), [200, 60, 0, 255], "filter {filter}");
    }
}

/// The colour table offset: width 1 at offset 7 reads entry 7 for every
/// coordinate.
#[test]
fn offset() {
    let mut r = regs(&P {
        width: 1,
        offset: 7,
        ..P::default()
    });
    colors(&mut r, 7, &[[1, 2, 3, 4]]);
    for u in [0.0, 0.5, 1.0] {
        assert_eq!(texel(&r, [u, 0.3]), [1, 2, 3, 4]);
    }
}

/// Odd shift adds 0.5 to U where floor(V) is odd, even shift where it is
/// even: u = 0.1 becomes 0.6 (entry 2) or stays (entry 0).
#[test]
fn shift() {
    for (mode, v, k) in [
        (1, 1.5, 2),
        (1, 0.5, 0),
        (2, 0.5, 2),
        (2, 1.5, 0),
        (0, 1.5, 0),
    ] {
        let mut r = regs(&P {
            u_shift: mode,
            ..P::default()
        });
        four(&mut r);
        assert_eq!(texel(&r, [0.1, v]), entry(k), "shift {mode} v {v}");
    }
    let mut r = regs(&P {
        v_shift: 1,
        rgb: 2,
        ..P::default()
    });
    four(&mut r);
    assert_eq!(texel(&r, [1.2, 0.1]), entry(2), "V shift by U");
}

/// Separate alpha: the alpha map of the alpha function times 255. V =
/// 0.4 through the identity is 102; a constant map of 2048 is 0.5 → 128.
/// Without separate alpha the colour table's alpha is used.
#[test]
fn separate_alpha() {
    let mut r = regs(&P {
        separate: true,
        alpha: 2,
        ..P::default()
    });
    four(&mut r);
    assert_eq!(texel(&r, [0.6, 0.4]), [110, 7, 9, 102]);
    put_table(&mut r, ALPHA, &constant(2048));
    assert_eq!(texel(&r, [0.6, 0.4]), [110, 7, 9, 128]);
    let mut r = regs(&P {
        alpha: 2,
        ..P::default()
    });
    four(&mut r);
    assert_eq!(texel(&r, [0.6, 0.4]), entry(2));
}

/// The RGB map: a constant 0.75 (3072) picks entry 3 of four whatever the
/// coordinate; citro3d's table of `1 - x` reverses the entries.
#[test]
fn rgb_map() {
    let mut r = regs(&P::default());
    four(&mut r);
    put_table(&mut r, RGB, &constant(3072));
    assert_eq!(texel(&r, [0.1, 0.0]), entry(3));
    put_table(&mut r, RGB, &table(|x| 1.0 - x));
    assert_eq!(texel(&r, [0.1, 0.0]), entry(3));
    assert_eq!(texel(&r, [0.9, 0.0]), entry(0));
}

/// relift's lattice hash (the hardware's is undocumented).
#[test]
fn noise_hash() {
    let pts = [(0, 0), (1, 0), (0, 1), (1, 1), (-1, 0), (2, 3), (-1, -1)];
    let want = [0, 0, 3, 1, 2, 0, 1];
    for (p, w) in pts.iter().zip(want) {
        assert_eq!(proctex::hash(p.0, p.1), w, "{p:?}");
    }
}

/// Noise at (0.25, 0.5), frequency 1, phase 0, identity noise table, U
/// amplitude 1 (fixed1.3.12 0x1000), V amplitude 0. Lattice (0, 0): hash
/// 0, gradient (1, 1), 0.25 + 0.5 = 0.75; (1, 0): hash 0, -0.75 + 0.5 =
/// -0.25; (0, 1): hash 3, gradient (-1, -1), -0.25 + 0.5 = 0.25; (1, 1):
/// hash 1, gradient (-1, 1), 0.75 - 0.5 = 0.25. Weights 0.25 and 0.5:
/// rows 0.5 and 0.25, noise 0.375; u' = 0.625 → 2.5 → entry 2 (without
/// noise entry 1). Amplitude 0 leaves the texel unchanged. V noise at
/// (0.25, 0.25) with V amplitude 1: lattice values 0.5, -0.5, 0.5, 0,
/// rows 0.25 and 0.375, noise 0.28125; v' = 0.53125 → 2.125 → entry 2.
#[test]
fn noise() {
    let mut r = regs(&P {
        noise: true,
        ..P::default()
    });
    four(&mut r);
    assert_eq!(texel(&r, [0.25, 0.5]), entry(1), "zero amplitude");
    let one = 0x3c00u32;
    r.write(id::PROCTEX + 1, 0x1000, 0xf);
    r.write(id::PROCTEX + 3, one | one << 16, 0xf);
    assert_eq!(texel(&r, [0.25, 0.5]), entry(2));
    let mut off = r.clone();
    off.write(id::PROCTEX, 1 | 1 << 3, 0xf);
    assert_eq!(texel(&off, [0.25, 0.5]), entry(1), "noise off");
    r.write(id::PROCTEX + 2, 0x1000, 0xf);
    r.write(id::PROCTEX + 1, 0, 0xf);
    four(&mut r);
    put_table(&mut r, RGB, &identity());
    let mut v = r.clone();
    v.write(id::PROCTEX, 1 | 1 << 3 | 2 << 6 | 1 << 15, 0xf);
    assert_eq!(texel(&v, [0.25, 0.25]), entry(2), "V noise");
}

struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        self.0
    }
    fn below(&mut self, n: u64) -> u32 {
        (self.next() % n) as u32
    }
    fn unit(&mut self, lo: f32, hi: f32) -> f32 {
        lo + (hi - lo) * (self.next() % 10_000) as f32 / 10_000.0
    }
}

/// Random register states, tables and coordinates: the compute form
/// equals `frag::eval` (and `proctex::texel`).
#[test]
fn random_states() {
    let mut r = Rng(0x9e37_79b9_7f4a_7c15);
    for _ in 0..40 {
        let mut g = regs(&P {
            u_clamp: r.below(6),
            v_clamp: r.below(6),
            rgb: r.below(16),
            alpha: r.below(16),
            separate: r.below(2) != 0,
            noise: r.below(2) != 0,
            u_shift: r.below(4),
            v_shift: r.below(4),
            filter: r.below(8),
            width: r.below(256),
            offset: r.below(256),
        });
        for t in [NOISE, RGB, ALPHA] {
            let w: Vec<u32> = (0..128).map(|_| r.next() as u32 & 0xff_ffff).collect();
            put_table(&mut g, t, &w);
        }
        for t in [COLOR, DIFF] {
            let w: Vec<u32> = (0..256).map(|_| r.next() as u32).collect();
            put_table(&mut g, t, &w);
        }
        let half = |r: &mut Rng| {
            let e = 10 + r.below(10);
            (e << 10 | r.below(1024) | r.below(2) << 15) & 0xffff
        };
        let (a, b, c) = (half(&mut r), half(&mut r), half(&mut r));
        g.write(id::PROCTEX + 1, r.below(0x10000) | a << 16, 0xf);
        g.write(id::PROCTEX + 2, r.below(0x10000) | b << 16, 0xf);
        g.write(id::PROCTEX + 3, c | half(&mut r) << 16, 0xf);
        let cfg = config(&g);
        let d = frag::data(&g.frag());
        let m = module(&cfg);
        for _ in 0..6 {
            let inp = Inputs {
                uv: [r.unit(-3.0, 3.0), r.unit(-3.0, 3.0)],
                ..Inputs::default()
            };
            let o = run_module(&m, &d, &inp);
            assert_eq!(o, frag::eval(&cfg, &d, &inp), "{cfg:?} {:?}", inp.uv);
            assert_eq!(o.color, proctex::texel(&cfg.proctex, &d, inp.uv));
        }
    }
}
