//! The single-precision floating-point instructions against known
//! answers from the SPU ISA 1.2, section 9.1 (pages 195 to 196) and each
//! instruction's page: a reference written here in `f64`, independently of
//! `fpcore.rs`'s integer arithmetic, over random and edge-case operands,
//! plus the cases the ISA states outright.
//!
//! The reference computes each result exactly (a product of two 24-bit
//! significands is exact in `f64`, and the one addition is kept exact as a
//! two-sum), then applies the ISA's one truncation, Smax saturation and
//! Smin flush.

use relift_cpu_spu::fpcore::{self, FEXT};
use relift_cpu_spu::lift::{FP_UNKNOWN, INVALID};
use relift_cpu_spu::{lift_word, regs};
use relift_ir::Flow;
use relift_ir::interp::{self, Error, FlatMemory, Intrinsics, State};

struct Rt;

impl Intrinsics for Rt {
    fn call(&mut self, name: &'static str, a: &[u128]) -> Result<u128, Error> {
        match name {
            FEXT => Ok(fpcore::eval(
                a[0] as u8,
                a[1] as u32,
                a[2] as u32,
                a[3] as u32,
                a[4] as u8,
            )),
            _ => Err(Error::UnknownIntrinsic(name)),
        }
    }
}

struct Spu {
    st: State,
    mem: FlatMemory,
}

impl Spu {
    fn new() -> Spu {
        Spu {
            st: State::new(regs::regs().len()),
            mem: FlatMemory {
                base: 0,
                bytes: vec![0; 0x4_0000],
            },
        }
    }

    fn r(&self, n: u8) -> u128 {
        self.st.regs[regs::gpr(n).index()]
    }

    fn set(&mut self, n: u8, v: u128) {
        self.st.regs[regs::gpr(n).index()] = v;
    }

    fn fpscr(&self) -> u128 {
        self.st.regs[regs::FPSCR.index()]
    }

    fn run(&mut self, word: u32) -> Flow {
        let l = lift_word(word, 0x100).unwrap_or_else(|e| panic!("{word:#010x}: {e}"));
        l.block.verify().expect("verifies");
        interp::run(&l.block, &mut self.st, &mut self.mem, &mut Rt)
            .expect("runs")
            .flow
    }
}

fn rr(op: u32, rb: u8, ra: u8, rt: u8) -> u32 {
    (op << 21) | (u32::from(rb) << 14) | (u32::from(ra) << 7) | u32::from(rt)
}

fn rrr(op: u32, rt: u8, rb: u8, ra: u8, rc: u8) -> u32 {
    (op << 28)
        | (u32::from(rt) << 21)
        | (u32::from(rb) << 14)
        | (u32::from(ra) << 7)
        | u32::from(rc)
}

fn ri8(op: u32, i8: u32, ra: u8, rt: u8) -> u32 {
    (op << 22) | ((i8 & 0xFF) << 14) | (u32::from(ra) << 7) | u32::from(rt)
}

fn words(v: u128) -> [u32; 4] {
    [
        (v >> 96) as u32,
        (v >> 64) as u32,
        (v >> 32) as u32,
        v as u32,
    ]
}

fn from_words(w: [u32; 4]) -> u128 {
    w.iter().fold(0, |a, x| (a << 32) | u128::from(*x))
}

// The reference.

/// The extended-range value of `x` (page 195): a zero exponent is zero,
/// exponent 255 is an ordinary number.
fn val(x: u32) -> f64 {
    let e = (x >> 23) & 0xFF;
    if e == 0 {
        return 0.0;
    }
    let m = f64::from((x & 0x7F_FFFF) | 0x80_0000);
    let v = m * 2f64.powi(e as i32 - 150);
    if x >> 31 == 1 { -v } else { v }
}

/// Whether an operand makes DIFF (page 196).
fn odd(x: u32) -> bool {
    let e = (x >> 23) & 0xFF;
    e == 0xFF || (e == 0 && x & 0x7F_FFFF != 0)
}

/// The flags of an FPSCR word: OVF, UNF, DIFF (page 200).
const OVF: u32 = 4;
const UNF: u32 = 2;
const DIFF: u32 = 1;

/// The exact value `v` truncated to an extended-range single, with flags.
fn trunc(v: f64) -> (u32, u32) {
    if v == 0.0 {
        return (0, 0);
    }
    let bits = v.abs().to_bits();
    let e = ((bits >> 52) & 0x7FF) as i32 - 1023;
    let frac = (bits & ((1 << 52) - 1)) >> 29;
    let lost = bits & ((1 << 29) - 1) != 0;
    let sign = u32::from(v < 0.0) << 31;
    let biased = e + 127;
    if biased > 255 || (biased == 255 && frac == 0x7F_FFFF && lost) {
        return (sign | 0x7FFF_FFFF, OVF | DIFF);
    }
    if biased < 1 {
        return (0, UNF | DIFF);
    }
    let r = sign | (biased as u32) << 23 | frac as u32;
    (r, if biased == 255 { DIFF } else { 0 })
}

/// `a + b` as the rounded `f64` sum and its exact error (Knuth's
/// two-sum: `a + b == s + err` exactly).
fn two_sum(a: f64, b: f64) -> (f64, f64) {
    let s = a + b;
    let bb = s - a;
    let err = (a - (s - bb)) + (b - bb);
    (s, err)
}

/// The exact value `s + err` truncated to an extended-range single. `s` is
/// the nearest `f64` to the exact value, so only when `s` sits on a single
/// boundary (its low 29 bits zero) can the error move the truncation: then
/// the `f64` next to `s` on the error's side stands for the exact value.
fn trunc2(s: f64, err: f64) -> (u32, u32) {
    if err == 0.0 || s.to_bits() & ((1 << 29) - 1) != 0 {
        return trunc(s);
    }
    let mag = s.abs().to_bits();
    let away = (err > 0.0) == (s > 0.0);
    let n = f64::from_bits(if away { mag + 1 } else { mag - 1 });
    trunc(if s < 0.0 { -n } else { n })
}

#[derive(Clone, Copy, Debug, PartialEq)]
enum Op {
    Fa,
    Fs,
    Fm,
    Fma,
    Fms,
    Fnms,
}

/// One slot of `op`. A product of two singles is exact in `f64`; the one
/// addition is exact as a two-sum.
fn reference(op: Op, a: u32, b: u32, c: u32) -> (u32, u32) {
    let (x, y, z) = (val(a), val(b), val(c));
    let ins = if odd(a) || odd(b) { DIFF } else { 0 };
    let ins3 = ins | if odd(c) { DIFF } else { 0 };
    let p = x * y;
    let ((v, e), d) = match op {
        Op::Fa => (two_sum(x, y), ins),
        Op::Fs => (two_sum(x, -y), ins),
        Op::Fm => ((p, 0.0), ins),
        Op::Fma => (two_sum(p, z), ins3),
        Op::Fms => (two_sum(p, -z), ins3),
        Op::Fnms => (two_sum(z, -p), ins3),
    };
    let (r, f) = trunc2(v, e);
    (r, f | d)
}

struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        self.0
    }

    /// A single: edge values, then exponents near the ends and near each
    /// other, then anything.
    fn f(&mut self, near: u32) -> u32 {
        let edges = [
            0u32,
            0x8000_0000,
            0x0000_0001,
            0x807F_FFFF,
            0x0080_0000,
            0x8080_0000,
            0x7FFF_FFFF,
            0xFFFF_FFFF,
            0x7F80_0000,
            0x7FC0_0000,
            0x3F80_0000,
            0xBF80_0000,
            0x7F7F_FFFF,
            0x0100_0000,
        ];
        let r = self.next();
        let frac = (r >> 8) as u32 & 0x7F_FFFF;
        let sign = ((r >> 40) as u32 & 1) << 31;
        match r % 8 {
            0 => edges[(r >> 3) as usize % edges.len()],
            1 => sign | (0xF0 + (r >> 50) as u32 % 16) << 23 | frac,
            2 => sign | (1 + (r >> 50) as u32 % 16) << 23 | frac,
            3 | 4 => {
                let e = ((near >> 23) & 0xFF) as i32 + (r >> 50) as i32 % 30 - 15;
                sign | (e.clamp(0, 255) as u32) << 23 | frac
            }
            _ => r as u32,
        }
    }
}

#[test]
fn arithmetic_matches_the_isa_rules() {
    let cases: &[(Op, u32)] = &[
        (Op::Fa, rr(0b01011000100, 4, 3, 6)),
        (Op::Fs, rr(0b01011000101, 4, 3, 6)),
        (Op::Fm, rr(0b01011000110, 4, 3, 6)),
        (Op::Fma, rrr(0b1110, 6, 4, 3, 5)),
        (Op::Fms, rrr(0b1111, 6, 4, 3, 5)),
        (Op::Fnms, rrr(0b1101, 6, 4, 3, 5)),
    ];
    let mut rng = Rng(0x2545_F491_4F6C_DD1D);
    for &(op, w) in cases {
        for _ in 0..4000 {
            let a: [u32; 4] = std::array::from_fn(|_| rng.f(0x3F80_0000));
            let b: [u32; 4] = std::array::from_fn(|i| rng.f(a[i]));
            let c: [u32; 4] = std::array::from_fn(|i| rng.f(a[i].wrapping_add(b[i])));
            let mut s = Spu::new();
            s.set(3, from_words(a));
            s.set(4, from_words(b));
            s.set(5, from_words(c));
            s.run(w);
            let got = words(s.r(6));
            let flags = words(s.fpscr());
            for i in 0..4 {
                let (r, f) = reference(op, a[i], b[i], c[i]);
                assert_eq!(
                    (got[i], flags[i] & 7),
                    (r, f),
                    "{op:?} slot {i}: a {:#010x} b {:#010x} c {:#010x}",
                    a[i],
                    b[i],
                    c[i]
                );
            }
        }
    }
}

#[test]
fn the_isa_stated_cases() {
    let fa = rr(0b01011000100, 4, 3, 6);
    let fm = rr(0b01011000110, 4, 3, 6);
    let one = |s: &mut Spu, w, a: u32, b: u32| {
        s.set(3, from_words([a; 4]));
        s.set(4, from_words([b; 4]));
        s.run(w);
        (words(s.r(6))[0], words(s.fpscr())[0] & 7)
    };
    let mut s = Spu::new();
    // 1.0 + 1.0 = 2.0.
    assert_eq!(one(&mut s, fa, 0x3F80_0000, 0x3F80_0000), (0x4000_0000, 0));
    // Truncation, the only rounding mode (page 196): 1 + 2^-24 stays 1;
    // -(1 + 2^-23) * (1 + 2^-23) truncates toward zero.
    assert_eq!(one(&mut s, fa, 0x3F80_0000, 0x3380_0000), (0x3F80_0000, 0));
    assert_eq!(one(&mut s, fm, 0xBF80_0001, 0x3F80_0001), (0xBF80_0002, 0));
    // Smax * 2 saturates to Smax with its sign (OVF, and DIFF for the
    // maximal exponent).
    let mut s = Spu::new();
    assert_eq!(
        one(&mut s, fm, 0xFFFF_FFFF, 0x4000_0000),
        (0xFFFF_FFFF, OVF | DIFF)
    );
    // IEEE's infinity is an ordinary number: 0x7F800000 is 2^128.
    let mut s = Spu::new();
    assert_eq!(
        one(&mut s, fm, 0x7F80_0000, 0x3F00_0000),
        (0x7F00_0000, DIFF)
    );
    // Smin * 0.5 underflows to +0 (UNF, DIFF); a denormal operand is zero
    // (DIFF).
    let mut s = Spu::new();
    assert_eq!(one(&mut s, fm, 0x8080_0000, 0x3F00_0000), (0, UNF | DIFF));
    let mut s = Spu::new();
    assert_eq!(
        one(&mut s, fa, 0x0000_0001, 0x3F80_0000),
        (0x3F80_0000, DIFF)
    );
    // A zero result is always +0 (page 195).
    let mut s = Spu::new();
    assert_eq!(one(&mut s, fa, 0xBF80_0000, 0x3F80_0000), (0, 0));
    assert_eq!(one(&mut s, fm, 0x8000_0000, 0x3F80_0000), (0, 0));
}

#[test]
fn flags_are_per_slot_and_sticky_and_fscr_moves_them() {
    let mut s = Spu::new();
    // Slot 1 overflows, slot 3 underflows.
    s.set(
        3,
        from_words([0x3F80_0000, 0x7FFF_FFFF, 0x3F80_0000, 0x0080_0000]),
    );
    s.set(
        4,
        from_words([0x3F80_0000, 0x7FFF_FFFF, 0x3F80_0000, 0x3F00_0000]),
    );
    s.run(rr(0b01011000110, 4, 3, 6));
    assert_eq!(words(s.fpscr()), [0, OVF | DIFF, 0, UNF | DIFF]);
    // Sticky: a clean operation keeps them.
    s.set(3, from_words([0x3F80_0000; 4]));
    s.set(4, from_words([0x3F80_0000; 4]));
    s.run(rr(0b01011000110, 4, 3, 6));
    assert_eq!(words(s.fpscr()), [0, OVF | DIFF, 0, UNF | DIFF]);
    // fscrrd reads them; fscrwr writes only the defined bits (page 200).
    s.run(0b01110011000 << 21 | 9);
    assert_eq!(s.r(9), s.fpscr());
    s.set(10, u128::MAX);
    s.run(rr(0b01110111010, 0, 10, 0));
    assert_eq!(s.fpscr(), 0x0000_0F07_0000_3F07_0000_3F07_0000_0F07);
    s.set(10, 0);
    s.run(rr(0b01110111010, 0, 10, 0));
    assert_eq!(s.fpscr(), 0);
}

#[test]
fn compares_are_in_extended_range() {
    let w = |op| rr(op, 4, 3, 6);
    let (fceq, fcgt, fcmeq, fcmgt) = (
        w(0b01111000010),
        w(0b01011000010),
        w(0b01111001010),
        w(0b01011001010),
    );
    let mut rng = Rng(0x9E37_79B9_7F4A_7C15);
    for _ in 0..4000 {
        let a: [u32; 4] = std::array::from_fn(|_| rng.f(0x4000_0000));
        let b: [u32; 4] = std::array::from_fn(|i| {
            if rng.next().is_multiple_of(4) {
                a[i] ^ 0x8000_0000
            } else {
                rng.f(a[i])
            }
        });
        let mut s = Spu::new();
        s.set(3, from_words(a));
        s.set(4, from_words(b));
        for (op, f) in [
            (fceq, (|x: f64, y: f64| x == y) as fn(f64, f64) -> bool),
            (fcgt, |x, y| x > y),
            (fcmeq, |x: f64, y: f64| x.abs() == y.abs()),
            (fcmgt, |x: f64, y: f64| x.abs() > y.abs()),
        ] {
            s.run(op);
            let got = words(s.r(6));
            for i in 0..4 {
                let want = if f(val(a[i]), val(b[i])) { u32::MAX } else { 0 };
                assert_eq!(got[i], want, "{op:#010x}: {:#010x} {:#010x}", a[i], b[i]);
            }
        }
        assert_eq!(s.fpscr(), 0, "compares set no flags (table 9-2)");
    }
    // Two zeros are equal whatever their fractions and signs (page 231).
    let mut s = Spu::new();
    s.set(3, from_words([0x0000_0001, 0x8000_0000, 0x007F_FFFF, 0]));
    s.set(
        4,
        from_words([0x8000_0000, 0x0000_0000, 0x8000_0001, 0x0040_0000]),
    );
    s.run(fceq);
    assert_eq!(s.r(6), u128::MAX);
    s.run(fcgt);
    assert_eq!(s.r(6), 0);
}

#[test]
fn conversions_match_the_isa_rules() {
    let mut rng = Rng(0xD1B5_4A32_D192_ED03);
    for k in 0..4000u32 {
        // I8 in the defined range: scale = bias - I8 in 0 to 127.
        let i8f = 28 + rng.next() as u32 % 128; // csflt, cuflt: 155 - I8
        let i8i = 46 + rng.next() as u32 % 128; // cflts, cfltu: 173 - I8
        let ints: [u32; 4] = std::array::from_fn(|i| match (k as usize + i) % 5 {
            0 => 0x8000_0000,
            1 => 0x7FFF_FFFF,
            2 => u32::MAX,
            _ => rng.next() as u32,
        });
        let fl: [u32; 4] = std::array::from_fn(|_| {
            let near = 0x4F00_0000 - ((rng.next() as u32 % 64) << 23);
            rng.f(near)
        });
        let mut s = Spu::new();
        s.set(3, from_words(ints));
        s.set(4, from_words(fl));
        let scale_f = 155 - i8f as i32;
        let scale_i = 173 - i8i as i32;
        s.run(ri8(0b0111011010, i8f, 3, 6));
        let got = words(s.r(6));
        for i in 0..4 {
            let (r, _) = trunc(f64::from(ints[i] as i32) / 2f64.powi(scale_f));
            assert_eq!(got[i], r, "csflt {:#010x} scale {scale_f}", ints[i]);
        }
        s.run(ri8(0b0111011011, i8f, 3, 6));
        let got = words(s.r(6));
        for i in 0..4 {
            let (r, _) = trunc(f64::from(ints[i]) / 2f64.powi(scale_f));
            assert_eq!(got[i], r, "cuflt {:#010x} scale {scale_f}", ints[i]);
        }
        s.run(ri8(0b0111011000, i8i, 4, 6));
        let got = words(s.r(6));
        for i in 0..4 {
            let v = (val(fl[i]) * 2f64.powi(scale_i)).trunc();
            let want = if v >= 2147483647.0 {
                0x7FFF_FFFF
            } else if v <= -2147483648.0 {
                0x8000_0000
            } else {
                v as i32 as u32
            };
            assert_eq!(got[i], want, "cflts {:#010x} scale {scale_i}", fl[i]);
        }
        s.run(ri8(0b0111011001, i8i, 4, 6));
        let got = words(s.r(6));
        for i in 0..4 {
            let v = (val(fl[i]) * 2f64.powi(scale_i)).trunc();
            let want = if v <= 0.0 {
                0
            } else if v >= 4294967295.0 {
                u32::MAX
            } else {
                v as u32
            };
            assert_eq!(got[i], want, "cfltu {:#010x} scale {scale_i}", fl[i]);
        }
    }
}

#[test]
fn only_the_unmeasured_conversion_corner_leaves_through_fp_unknown() {
    let mut s = Spu::new();
    // fi with an estimate exponent of 0 or 1 has a value now (probe 2).
    s.set(
        4,
        from_words([0x0080_0000, 0x3F80_0000, 0x0000_0001, 0x3F80_0000]),
    );
    s.set(3, from_words([0x3F80_0000; 4]));
    assert_eq!(
        s.run(rr(0b01111010100, 4, 3, 6)),
        Flow::Jump,
        "fi, low exponent"
    );
    // Every undefined scale lifts and runs for ordinary operands.
    s.set(3, from_words([0x3F80_0000, 0, 0x8000_0000, 0x4F00_0000]));
    for (op, ok) in [
        (0b0111011010, 28..156),
        (0b0111011011, 28..156),
        (0b0111011000, 46..174),
        (0b0111011001, 46..174),
    ] {
        for i8 in (0..256).filter(|i| !ok.contains(i)) {
            let w = ri8(op, i8, 3, 6);
            assert_eq!(s.run(w), Flow::Jump, "{w:#010x}");
        }
    }
    // cflts with an exponent field at or past 241 + I8, cfltu with a
    // positive one at or past 242 + I8: what the probe does not determine.
    s.set(3, from_words([0x7F80_0000, 0, 0, 0]));
    assert_eq!(s.run(ri8(0b0111011000, 14, 3, 6)), Flow::Trap(FP_UNKNOWN));
    assert_eq!(s.run(ri8(0b0111011001, 13, 3, 6)), Flow::Trap(FP_UNKNOWN));
    assert_eq!(s.run(ri8(0b0111011001, 14, 3, 6)), Flow::Jump);
    s.set(3, from_words([0xFF80_0000, 0, 0, 0]));
    assert_eq!(
        s.run(ri8(0b0111011001, 0, 3, 6)),
        Flow::Jump,
        "cfltu, negative"
    );
}

#[test]
fn the_optional_double_compares_stop_at_the_instruction() {
    // dfceq, dfcmeq, dfcgt, dfcmgt, dftsv (pages 226 to 230): the PS3's
    // SPU stops at each (probe 2), so the lifted block is the guard
    // INVALID before any register changes.
    let mut s = Spu::new();
    s.set(3, from_words([0x3FF0_0000, 0, 0x3FF0_0000, 0]));
    s.set(6, from_words([1, 2, 3, 4]));
    for w in [
        rr(0b01111000011, 3, 3, 6),
        rr(0b01111001011, 3, 3, 6),
        rr(0b01011000011, 3, 3, 6),
        rr(0b01011001011, 3, 3, 6),
        0b01110111111 << 21 | 0x7F << 14 | 3 << 7 | 6,
        // The probe's own words (fp_probe2.elf).
        0x7875_6D56,
        0x7977_ACDF,
        0x5877_AC5F,
        0x5975_6BD6,
        0x77E8_2ADD,
    ] {
        assert_eq!(s.run(w), Flow::Trap(INVALID), "{w:#010x}");
        assert_eq!(s.r(6), from_words([1, 2, 3, 4]), "{w:#010x}");
    }
}

/// Console-recorded values of `cflts` and `cfltu` (a CECHC04 on firmware
/// 4.81): the instruction, I8, the input word and the result. Every one
/// has I8 from 0 to 16, a scale of 157 to 173, which the ISA leaves
/// undefined (pages 221 and 223); the model gives each one's value.
const CONSOLE: &[(&str, u32, u32, u32)] = &[
    ("cflts", 15, 0x0000_0000, 0x7FFF_FFFF),
    ("cflts", 16, 0x0000_0000, 0x0000_0000),
    ("cflts", 15, 0x8065_2112, 0x8000_0000),
    ("cfltu", 14, 0x0000_0000, 0xFFFF_FFFF),
    ("cfltu", 14, 0x42DB_9056, 0xFFFF_FFFF),
    ("cfltu", 0, 0xF84D_EADE, 0x0000_0000),
    ("cfltu", 1, 0x797A_16E5, 0xFFFF_FFFF),
];

#[test]
fn console_values_at_undefined_scales_match() {
    for &(op, i8, input, console) in CONSOLE {
        let o = if op == "cflts" {
            0b0111011000
        } else {
            0b0111011001
        };
        let mut s = Spu::new();
        s.set(3, from_words([input; 4]));
        assert_eq!(
            s.run(ri8(o, i8, 3, 6)),
            Flow::Jump,
            "{op} {i8} {input:#010x}"
        );
        assert_eq!(s.r(6), from_words([console; 4]), "{op} {i8} {input:#010x}");
    }
}
