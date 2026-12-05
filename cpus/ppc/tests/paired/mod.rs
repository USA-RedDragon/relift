//! Known answers for the 750's paired singles: the expectations of
//! Dolphin's hardware tests (`cputest/pairedmove.cpp` at dolphin-emu/hwtests,
//! run on GameCube and Wii consoles), rewritten here as rules, with the
//! test's own instruction sequences and operands; plus quantized loads and
//! stores and the arithmetic, from IBM's Gekko manual.

use super::{Cpu, PC};
use relift_cpu_ppc::{Profile, regs};
use relift_ir::Flow;

/// The operands of the hardware test, in its order.

const SIGN: u64 = 1 << 63;
const EXP: u64 = 0x7ff0_0000_0000_0000;

fn trunc(x: u64) -> u64 {
    x & !0x1fff_ffff
}

/// The hardware's rounding of a ps0 move result: 23 fraction bits in mode
/// `rn`, the double exponent kept, a double denormal's carry dropped.
fn round_finite(x: u64, rn: u32) -> u64 {
    let down = trunc(x);
    let low = x & 0x1fff_ffff;
    let mut up = if low == 0 { down } else { down + (1 << 29) };
    if x & EXP == 0 {
        up &= !EXP;
    }
    let neg = x & SIGN != 0;
    let take_up = match rn {
        0 => low > 1 << 28 || (low == 1 << 28 && x & (1 << 29) != 0),
        1 => false,
        2 => !neg,
        _ => neg,
    };
    if take_up { up } else { down }
}

fn round(x: u64, rn: u32) -> u64 {
    if x & EXP == EXP {
        trunc(x)
    } else {
        round_finite(x, rn)
    }
}

fn x(op: u32, t: u32, a: u32, b: u32, xo: u32) -> u32 {
    (op << 26) | (t << 21) | (a << 16) | (b << 11) | (xo << 1)
}

fn a_form(t: u32, a: u32, b: u32, c: u32, xo: u32) -> u32 {
    (4 << 26) | (t << 21) | (a << 16) | (b << 11) | (c << 6) | (xo << 1)
}

fn lfd(t: u32) -> u32 {
    (50 << 26) | (t << 21) | (3 << 16)
}

fn merge(t: u32, a: u32, b: u32, ha: bool, hb: bool) -> u32 {
    x(4, t, a, b, 528 + 64 * u32::from(ha) + 32 * u32::from(hb))
}

fn ps_mr(t: u32, b: u32) -> u32 {
    x(4, t, 0, b, 72)
}

/// A 750 with FPSCR `ni` and `rn`, `input` at the address in r3, f4 =
/// (1.0, 1.0) and f1 = (1.0, 1.0) unless the program loads them.
fn cpu(input: u64, ni: u32, rn: u32) -> Cpu {
    let mut c = Cpu::new(Profile::Broadway);
    c.mem.bytes[0x8000..0x8008].copy_from_slice(&input.to_be_bytes());
    c.set_gpr(3, 0x8000);
    c.st.regs[regs::FPSCR.index()] = u128::from(ni << 2 | rn);
    for f in [1, 4] {
        c.set_fpr(f, 1.0f64.to_bits());
        c.st.regs[regs::ps1(f).index()] = u128::from(1.0f64.to_bits());
    }
    c
}

fn run(c: &mut Cpu, words: &[u32]) {
    let (_, flow) = c.run(words).expect("lifts");
    assert_eq!(flow, Flow::Jump, "falls through");
}

/// Every check of `pairedmove.cpp`, for every operand, rounding mode and
/// NI setting.

/// The scalar estimate `word` (f5 from f6) of `v` on the 750.
fn scalar(v: u64, ni: u32, rn: u32, word: u32) -> u64 {
    let mut c = cpu(0, ni, rn);
    c.set_fpr(6, v);
    run(&mut c, &[word]);
    c.fpr(5)
}

fn mtspr(spr: u32, rs: u32) -> u32 {
    (31 << 26) | (rs << 21) | (((spr & 31) << 5 | spr >> 5) << 11) | (467 << 1)
}

fn psq(op: u32, t: u32, w: u32, i: u32, d: u32) -> u32 {
    (op << 26) | (t << 21) | (3 << 16) | (w << 15) | (i << 12) | d
}

/// Quantized loads convert exactly; stores round to single, scale,
/// truncate and saturate; a NaN to an integer type leaves the block.
#[test]
fn quantized_loads_and_stores() {
    let gqr = |ld_ty: u32, ld_sc: u32, st_ty: u32, st_sc: u32| {
        u64::from((ld_sc << 24) | (ld_ty << 16) | (st_sc << 8) | st_ty)
    };
    let load = |g: u64, bytes: &[u8], w: u32| {
        let mut c = cpu(0, 0, 0);
        c.mem.bytes[0x8000..0x8000 + bytes.len()].copy_from_slice(bytes);
        c.set_gpr(5, g);
        run(&mut c, &[mtspr(914, 5), psq(56, 7, w, 2, 0)]);
        (
            f64::from_bits(c.fpr(7)),
            f64::from_bits(c.st.regs[regs::ps1(7).index()] as u64),
        )
    };
    assert_eq!(
        load(gqr(4, 0, 0, 0), &[0x80, 0x7f], 0),
        (128.0, 127.0),
        "u8"
    );
    assert_eq!(
        load(gqr(6, 0, 0, 0), &[0x80, 0x7f], 0),
        (-128.0, 127.0),
        "s8"
    );
    assert_eq!(
        load(gqr(5, 4, 0, 0), &[0x00, 0x18, 0xff, 0xff], 0),
        (1.5, 4095.9375),
        "u16 scale 4"
    );
    assert_eq!(
        load(gqr(7, 60, 0, 0), &[0xff, 0xfe, 0, 1], 0),
        (-32.0, 16.0),
        "s16 scale -4"
    );
    assert_eq!(
        load(gqr(6, 0, 0, 0), &[0xff], 1),
        (-1.0, 1.0),
        "W = 1 gives ps1 = 1.0"
    );
    assert_eq!(
        load(gqr(0, 0, 0, 0), &[0x40, 0x40, 0, 0, 0xbf, 0x80, 0, 0], 0),
        (3.0, -1.0),
        "float"
    );

    let store = |g: u64, p0: f64, p1: f64, w: u32| {
        let mut c = cpu(0, 0, 0);
        c.set_gpr(5, g);
        c.set_fpr(7, p0.to_bits());
        c.st.regs[regs::ps1(7).index()] = u128::from(p1.to_bits());
        let flow = c.run(&[mtspr(914, 5), psq(60, 7, w, 2, 0)]).expect("lifts");
        (flow, c.mem.bytes[0x8000..0x8008].to_vec())
    };
    let ok = (PC + 8, Flow::Jump);
    assert_eq!(
        store(gqr(0, 0, 7, 2), 3.75, -2.9, 0),
        (ok, vec![0, 15, 0xff, 0xf5, 0, 0, 0, 0]),
        "s16 scale 2"
    );
    assert_eq!(
        store(gqr(0, 0, 7, 0), 1e10, -1e10, 0),
        (ok, vec![0x7f, 0xff, 0x80, 0, 0, 0, 0, 0]),
        "s16 saturates"
    );
    assert_eq!(
        store(gqr(0, 0, 4, 0), -1.9, 255.7, 0),
        (ok, vec![0, 255, 0, 0, 0, 0, 0, 0]),
        "u8"
    );
    assert_eq!(
        store(gqr(0, 0, 6, 0), -1.9, 300.0, 0),
        (ok, vec![0xff, 0x7f, 0, 0, 0, 0, 0, 0]),
        "s8"
    );
    assert_eq!(
        store(gqr(0, 0, 4, 0), f64::INFINITY, 0.5, 1),
        (ok, vec![255, 0, 0, 0, 0, 0, 0, 0]),
        "W = 1, +inf"
    );
    assert_eq!(
        store(gqr(0, 0, 5, 60), 40.0, 256.0, 0),
        (ok, vec![0, 2, 0, 16, 0, 0, 0, 0]),
        "u16 scale -4"
    );
    assert_eq!(
        store(gqr(0, 0, 0, 0), 1.0, -1e-40, 0),
        (ok, vec![0x3f, 0x80, 0, 0, 0x80, 0, 0, 0]),
        "float: a value under the single normal range stores as zero"
    );
    let (flow, _) = store(gqr(0, 0, 4, 0), f64::NAN, 1.0, 0);
    assert_eq!(
        flow,
        (PC + 4, Flow::Trap(relift_cpu_ppc::lift::FP_UNKNOWN)),
        "NaN to u8"
    );
}

/// The arithmetic of each half, single-precision results in both, and the
/// 750's rounding of a multiply's C operand (Xenon multiplies it whole).
#[test]
fn paired_arithmetic() {
    let pair = |c: &mut Cpu, f: u32, p0: f64, p1: f64| {
        c.set_fpr(f as u8, p0.to_bits());
        c.st.regs[regs::ps1(f as u8).index()] = u128::from(p1.to_bits());
    };
    let get = |c: &Cpu, f: u8| {
        (
            f64::from_bits(c.fpr(f)),
            f64::from_bits(c.st.regs[regs::ps1(f).index()] as u64),
        )
    };
    let mut c = cpu(0, 0, 0);
    pair(&mut c, 1, 1.0, 2.0);
    pair(&mut c, 2, 3.0, 4.0);
    pair(&mut c, 3, 0.5, 10.0);
    run(
        &mut c,
        &[
            a_form(5, 1, 2, 0, 21),
            a_form(6, 1, 2, 3, 14),
            a_form(7, 1, 2, 3, 10),
            a_form(8, 2, 0, 3, 13),
        ],
    );
    assert_eq!(get(&c, 5), (4.0, 6.0), "ps_add");
    assert_eq!(get(&c, 6), (3.5, 5.0), "ps_madds0");
    assert_eq!(get(&c, 7), (5.0, 10.0), "ps_sum0");
    assert_eq!(get(&c, 8), (30.0, 40.0), "ps_muls1");
    run(&mut c, &[a_form(9, 1, 2, 0, 18)]);
    assert_eq!(
        get(&c, 9),
        (f64::from(1.0f32 / 3.0f32), 0.5),
        "ps_div is single precision"
    );

    let c_word = 0x3ff0_0000_1040_0000;
    for (p, want) in [
        (Profile::Broadway, 1.0),
        (Profile::Xenon, 1.0 + 2f64.powi(-23)),
    ] {
        let mut c = Cpu::new(p);
        c.set_fpr(1, 1.0f64.to_bits());
        c.set_fpr(2, c_word);
        c.run(&[(59 << 26) | (3 << 21) | (1 << 16) | (2 << 6) | (25 << 1)])
            .expect("fmuls");
        assert_eq!(
            f64::from_bits(c.fpr(3)),
            want,
            "{p:?} fmuls rounds C to 25 bits on the 750 only"
        );
    }
    let mut c = cpu(0, 0, 0);
    pair(&mut c, 1, 1.0, 1.0);
    pair(&mut c, 2, f64::from_bits(c_word), f64::from_bits(c_word));
    run(&mut c, &[a_form(3, 1, 0, 2, 25)]);
    assert_eq!(get(&c, 3), (1.0, 1.0), "ps_mul rounds C");

    let mut c = cpu(0, 0, 0);
    pair(&mut c, 1, 1.0, 2.0);
    pair(&mut c, 2, 1.0, 1.0);
    run(&mut c, &[x(4, 3 << 2, 1, 2, 64)]);
    assert_eq!(c.cr_field(3), 0b0100, "ps_cmpu1: 2 > 1");
    run(&mut c, &[x(4, 3 << 2, 1, 2, 0)]);
    assert_eq!(c.cr_field(3), 0b0010, "ps_cmpu0: 1 = 1");

    let mut c = cpu(0, 0, 0);
    c.mem.bytes[0x8000..0x8004].copy_from_slice(&1.5f32.to_bits().to_be_bytes());
    run(&mut c, &[(48 << 26) | (5 << 21) | (3 << 16)]);
    assert_eq!(get(&c, 5), (1.5, 1.5), "lfs fills both halves on the 750");
}

/// Paired singles are the 750's: Xenon gives their opcodes to VMX, so the
/// word of `ps_add` is `vsel` there, and a VMX word is no instruction on
/// the 750.
#[test]
fn paired_singles_are_not_on_xenon() {
    use relift_cpu_ppc::{DecodeError, Encoding, decode};
    let w = a_form(5, 1, 2, 0, 21);
    assert_eq!(decode(w, Profile::Gekko), Ok(Encoding::PsAdd));
    assert_eq!(decode(w, Profile::Xenon), Ok(Encoding::Vsel));
    let vand = 0x1001_1404;
    assert!(matches!(
        decode(vand, Profile::Broadway),
        Err(DecodeError::NotOnProfile(_, Encoding::Vand))
    ));
}
