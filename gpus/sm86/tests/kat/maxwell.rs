//! Known answers for the Maxwell (Switch 1) forms the SM53 lowering gives the translator: each Maxwell word is
//! encoded from its fields, lowered by `relift_gpu_sm53::lower`, put in place of the recorded `IMAD R12, R4, R5,
//! R6` of the `int` family (with any other instructions it needs before it), run by the SPIR-V interpreter, and its
//! `R12` compared with a reference computed here from the instruction's definition (Ryujinx's emitters,
//! envytools' and nouveau's operand fields; see `gpus/sm53/src/lower/table.rs` for each row's sources).

use super::{behaviors, exec, file};
use crate::common::translate_with;
use relift_gpu_nv::Inst;
use relift_gpu_nv::translate::pseudo::CC_C;
use relift_gpu_nv::translate::{HostProfile, Options};
use relift_gpu_sm53::field::Kind;
use relift_gpu_sm53::form::ENCODINGS;
use relift_gpu_sm53::lower::flow::Flow;
use relift_gpu_sm53::lower::{Lowered, lower, lower_with};
use relift_gpu_sm53::{Op, Src};
use relift_gpu_spvi::{Denorm, Module};

/// The Maxwell instruction of `op` in form `src` with `fields` (unguarded).
fn maxwell(op: Op, src: Src, fields: &[(&str, u64)]) -> relift_gpu_sm53::Inst {
    let e = ENCODINGS
        .iter()
        .find(|e| (e.op, e.src) == (op, src))
        .expect("an encoding");
    let mut w = e.bits;
    for &(name, v) in fields.iter().chain(&[("Pred", 7)]) {
        let f = e.form.field(name).unwrap_or_else(|| panic!("field {name}"));
        for &(shift, mask) in f.parts {
            let v = if f.kind == Kind::Bool && v != 0 {
                mask
            } else {
                v & mask
            };
            w = (w & !(mask << shift)) | (v << shift);
        }
    }
    relift_gpu_sm53::Inst::decode(w, 8).expect("decodes")
}

/// The translator's instruction of a lowering that is not a stop.
fn ok(l: Lowered) -> Inst {
    match l {
        Lowered::Exact(i) | Lowered::Pseudo(i) => i,
        Lowered::Stop(r) => panic!("stops: {r}"),
    }
}

/// A program's flow with the condition code tests of `mask` read (see `Flow::cc_tests`).
fn flow(mask: u32, znv: bool) -> Flow {
    Flow {
        cc: Some(CC_C),
        cc_tests: mask,
        cc_znv: znv,
        ..Flow::default()
    }
}

/// The recorded `IMAD R12, R4, R5, R6` program with `seq` in place of the IMAD, as a module, its outputs and the
/// denormal behaviors the host may show for it.
fn module(seq: &[Inst]) -> (Module, usize, Vec<(Denorm, bool)>) {
    let f = file::load("int");
    let v = f
        .variants
        .iter()
        .find(|v| v.label == "IMAD")
        .expect("IMAD recorded");
    let mut p = relift_gpu_sm86::program::parse(&v.code);
    let k = p
        .code
        .iter()
        .position(|d| {
            d.as_ref().is_ok_and(|i| {
                i.mnemonic == "IMAD"
                    && i.ops.first() == Some(&relift_gpu_nv::Operand::Reg(12, Default::default()))
            })
        })
        .expect("an IMAD");
    p.code.splice(k..=k, seq.iter().cloned().map(Ok));
    let o = Options {
        host: HostProfile::preset("lavapipe").unwrap(),
        ..Options::default()
    };
    let s = translate_with(&p, &o).unwrap_or_else(|e| panic!("{seq:?}: {e}"));
    let m = Module::parse(&s.spirv);
    let b = behaviors(&m, &o.host);
    (m, v.outs, b)
}

/// R12 after `seq` with R4, R5, R6, R7 from `row`, the same under every denormal behavior the host may show.
fn run(m: &(Module, usize, Vec<(Denorm, bool)>), row: [u32; 4]) -> u32 {
    let mut got = None;
    for &b in &m.2 {
        let r = exec(&m.0, b, false, &row, m.1)[0];
        assert!(got.is_none_or(|g| g == r), "behaviors differ on {row:08x?}");
        got = Some(r);
    }
    got.expect("a behavior")
}

/// The integer rows of the `int` family plus edge words.
fn int_rows() -> Vec<[u32; 4]> {
    let mut v: Vec<[u32; 4]> = file::load("int").rows;
    let edges = [
        0,
        1,
        2,
        0x7f,
        0x80,
        0xff,
        0x7fff,
        0x8000,
        0xffff,
        0x7fff_ffff,
        0x8000_0000,
        0xffff_ffff,
    ];
    for &a in &edges {
        for &b in &edges {
            v.push([a, b, a ^ b.rotate_left(7), b]);
        }
    }
    v
}

/// Float rows: the `fcmp` family's operands (zeros, denormals, infinities, NaNs and ordinary values) as the
/// compared C, with A and B distinct words.
fn float_rows() -> Vec<[u32; 4]> {
    let mut v = Vec::new();
    for r in file::load("fcmp").rows {
        for c in [r[0], r[1]] {
            v.push([0x1111_1111 ^ c, 0x2222_2222 ^ r[1], c, 0]);
        }
    }
    for c in [
        0,
        0x8000_0000,
        1,
        0x8000_0001,
        0x7f80_0000,
        0xff80_0000,
        0x7fc0_0000,
        0xffff_ffff,
        0x3f80_0000,
    ] {
        v.push([0xaaaa_aaaa, 0x5555_5555, c, 0]);
    }
    v
}

fn is_nan(x: u32) -> bool {
    x & 0x7fff_ffff > 0x7f80_0000
}

/// Maxwell's float comparison `cmp` (FComp 0 to 15: F, LT, EQ, LE, GT, NE, GE, NUM, NAN, then the unordered
/// LT to GE, T) of `a` and `b`: ordered tests are false on a NaN, unordered ones true; -0 equals +0.
fn fcomp(cmp: u64, a: f32, b: f32) -> bool {
    let nan = a.is_nan() || b.is_nan();
    let ord = |c: u64| match c {
        1 => a < b,
        2 => a == b,
        3 => a <= b,
        4 => a > b,
        5 => a != b && !nan,
        6 => a >= b,
        _ => unreachable!(),
    };
    match cmp {
        0 => false,
        1..=6 => ord(cmp),
        7 => !nan,
        8 => nan,
        9..=14 => nan || ord(cmp - 8),
        _ => true,
    }
}

/// `FCMP Rd, A, B, C`: Rd = A where C cmp 0.0 holds, else B; `.FTZ` flushes a denormal C to zero first.
#[test]
fn maxwell_fcmp_selects_on_its_third_source_against_zero() {
    let rows = float_rows();
    for cmp in 0..16u64 {
        for ftz in [0, 1] {
            let i = maxwell(
                Op::Fcmp,
                Src::Reg,
                &[
                    ("Dest", 12),
                    ("SrcA", 4),
                    ("SrcB", 5),
                    ("SrcC", 6),
                    ("FComp", cmp),
                    ("Ftz", ftz),
                ],
            );
            let m = module(&[ok(lower(&i))]);
            for r in &rows {
                let mut c = r[2];
                if ftz == 1 && c & 0x7f80_0000 == 0 {
                    c &= 0x8000_0000;
                }
                let want = if fcomp(cmp, f32::from_bits(c), 0.0) {
                    r[0]
                } else {
                    r[1]
                };
                assert_eq!(run(&m, *r), want, "FCMP {cmp} ftz {ftz} on {r:08x?}");
            }
        }
    }
    // The immediate form: B is the Imm20's float (its top 20 bits).
    let i = maxwell(
        Op::Fcmp,
        Src::Imm,
        &[
            ("Dest", 12),
            ("SrcA", 4),
            ("Imm20", 0x3f800),
            ("SrcC", 6),
            ("FComp", 1),
        ],
    );
    let m = module(&[ok(lower(&i))]);
    for r in &rows {
        let want = if fcomp(1, f32::from_bits(r[2]), 0.0) {
            r[0]
        } else {
            0x3f80_0000
        };
        assert_eq!(run(&m, *r), want, "FCMP.LT imm on {r:08x?}");
    }
}

/// `ISCADD Rd, A, B, s` with a negated A (AvgMode 2, bit 49) or B (AvgMode 1, bit 48): Rd = (±A << s) + ±B,
/// wrapping, in the register and immediate forms.
#[test]
fn maxwell_iscadd_negates_either_operand() {
    let rows = int_rows();
    for (avg, s) in [
        (1u64, 0u64),
        (1, 3),
        (2, 0),
        (2, 1),
        (2, 7),
        (2, 31),
        (0, 5),
    ] {
        let i = maxwell(
            Op::Iscadd,
            Src::Reg,
            &[
                ("Dest", 12),
                ("SrcA", 4),
                ("SrcB", 5),
                ("Imm5", s),
                ("AvgMode", avg),
            ],
        );
        let m = module(&[ok(lower(&i))]);
        for r in &rows {
            let a = r[0] << s;
            let a = if avg == 2 { a.wrapping_neg() } else { a };
            let b = if avg == 1 { r[1].wrapping_neg() } else { r[1] };
            assert_eq!(
                run(&m, *r),
                a.wrapping_add(b),
                "ISCADD avg {avg} s {s} on {r:08x?}"
            );
        }
    }
    for imm in [0u64, 1, 0x7ffff, 0x80000, 0xfffff] {
        let i = maxwell(
            Op::Iscadd,
            Src::Imm,
            &[
                ("Dest", 12),
                ("SrcA", 4),
                ("Imm20", imm),
                ("Imm5", 2),
                ("AvgMode", 2),
            ],
        );
        let m = module(&[ok(lower(&i))]);
        let b = ((imm as u32) << 12) as i32 >> 12;
        for r in &rows {
            let want = (r[0] << 2).wrapping_neg().wrapping_add(b as u32);
            assert_eq!(run(&m, *r), want, "ISCADD imm {imm:x} on {r:08x?}");
        }
    }
}

/// `ISrcDstFmt` of `(signed, bits)`.
fn ty(signed: bool, bits: u32) -> u64 {
    u64::from(signed) << 2 | u64::from(bits.trailing_zeros() - 3)
}

/// Maxwell `I2I` as Ryujinx's EmitI2I defines it: the selected byte or half extended by the source type, its
/// wrapping absolute value and negation, and with `.SAT` a clamp to the destination type.
fn i2i_ref(
    x: u32,
    d: (bool, u32),
    s: (bool, u32),
    sel: u32,
    sat: bool,
    abs: bool,
    neg: bool,
) -> u32 {
    let mut v = if s.1 == 32 {
        x
    } else {
        let f = (x >> (8 * sel)) & ((1u32 << s.1) - 1);
        if s.0 {
            ((f << (32 - s.1)) as i32 >> (32 - s.1)) as u32
        } else {
            f
        }
    };
    if abs {
        v = (v as i32).wrapping_abs() as u32;
    }
    if neg {
        v = v.wrapping_neg();
    }
    if sat {
        v = match d {
            (true, 32) => v,
            (true, b) => {
                let lo = -(1i64 << (b - 1));
                let hi = (1i64 << (b - 1)) - 1;
                i64::from(v as i32).clamp(lo, hi) as i32 as u32
            }
            (false, 32) => v,
            (false, b) => v.min((1u32 << b) - 1),
        };
    }
    v
}

/// An I2I case: destination and source (signed, bits), selection, `.SAT`, `.ABS`, `.NEG`.
type I2iCase = ((bool, u32), (bool, u32), u32, bool, bool, bool);

/// `I2I` in the cases the lowering takes: narrowing with `.SAT` of the same signedness, `.ABS` and `.NEG`, byte and
/// half selections, and the register and constant forms.
#[test]
fn maxwell_i2i_extends_negates_and_saturates() {
    let rows = int_rows();
    let cases: &[I2iCase] = &[
        ((false, 16), (false, 32), 0, true, false, false),
        ((false, 8), (false, 32), 0, true, false, false),
        ((true, 16), (true, 32), 0, true, false, false),
        ((true, 8), (true, 32), 0, true, false, false),
        ((true, 32), (true, 32), 0, false, true, false),
        ((true, 32), (true, 32), 0, false, false, true),
        ((true, 32), (true, 32), 0, false, true, true),
        ((false, 32), (false, 32), 0, false, false, false),
        ((false, 32), (false, 8), 0, false, false, false),
        ((false, 32), (false, 8), 3, false, false, false),
        ((true, 32), (true, 8), 1, false, false, false),
        ((true, 32), (true, 16), 2, false, false, false),
        ((false, 32), (false, 16), 0, false, true, true),
        ((true, 16), (true, 8), 2, true, false, true),
    ];
    for &(d, s, sel, sat, abs, neg) in cases {
        let i = maxwell(
            Op::I2i,
            Src::Reg,
            &[
                ("Dest", 12),
                ("SrcB", 5),
                ("IDstFmt", ty(d.0, d.1)),
                ("ISrcFmt", ty(s.0, s.1)),
                ("ByteSel", u64::from(sel)),
                ("Sat", u64::from(sat)),
                ("AbsB", u64::from(abs)),
                ("NegB", u64::from(neg)),
            ],
        );
        let m = module(&[ok(lower(&i))]);
        for r in &rows {
            let want = i2i_ref(r[1], d, s, sel, sat, abs, neg);
            assert_eq!(
                run(&m, *r),
                want,
                "I2I {d:?} {s:?} sel {sel} sat {sat} abs {abs} neg {neg} on {:08x}",
                r[1]
            );
        }
    }
    for (d, s, sel) in [
        ((true, 16), (false, 32), 0u32),
        ((false, 32), (false, 16), 1),
    ] {
        let i = maxwell(
            Op::I2i,
            Src::Reg,
            &[
                ("Dest", 12),
                ("SrcB", 5),
                ("IDstFmt", ty(d.0, d.1)),
                ("ISrcFmt", ty(s.0, s.1)),
                ("ByteSel", u64::from(sel)),
                ("Sat", 1),
            ],
        );
        assert!(
            matches!(lower(&i), Lowered::Stop(_)),
            "{d:?} {s:?} {sel} stops"
        );
    }
}

/// Maxwell's `IADD3` as Ryujinx's EmitIadd3 defines it.
fn iadd3_ref(r: [u32; 4], lrs: u64, parts: [u64; 3], negs: [bool; 3]) -> u32 {
    let src = [r[0], r[1], r[2]];
    let v: Vec<u32> = (0..3)
        .map(|k| {
            let x = match parts[k] {
                1 => src[k] & 0xffff,
                2 => src[k] >> 16,
                _ => src[k],
            };
            if negs[k] { x.wrapping_neg() } else { x }
        })
        .collect();
    let s = v[0].wrapping_add(v[1]);
    let s = match lrs {
        1 => s >> 16,
        2 => s << 16,
        _ => s,
    };
    s.wrapping_add(v[2])
}

/// `IADD3` with the right or left shift of A + B, the half selections and negated sources.
#[test]
fn maxwell_iadd3_shifts_and_selects_halves() {
    let rows = int_rows();
    let cases: &[(u64, [u64; 3], [bool; 3])] = &[
        (0, [0, 0, 0], [false, false, false]),
        (0, [0, 0, 0], [true, false, true]),
        (1, [0, 0, 0], [false, false, false]),
        (1, [1, 2, 0], [false, false, false]),
        (2, [0, 0, 0], [false, true, false]),
        (2, [2, 1, 1], [true, false, false]),
        (0, [1, 1, 2], [false, false, true]),
        (1, [2, 2, 2], [true, true, true]),
    ];
    for &(lrs, parts, negs) in cases {
        let i = maxwell(
            Op::Iadd3,
            Src::Reg,
            &[
                ("Dest", 12),
                ("SrcA", 4),
                ("SrcB", 5),
                ("SrcC", 6),
                ("Lrs", lrs),
                ("Apart", parts[0]),
                ("Bpart", parts[1]),
                ("Cpart", parts[2]),
                ("NegA", u64::from(negs[0])),
                ("NegB", u64::from(negs[1])),
                ("NegC", u64::from(negs[2])),
            ],
        );
        let m = module(&[ok(lower(&i))]);
        for r in &rows {
            assert_eq!(
                run(&m, *r),
                iadd3_ref(*r, lrs, parts, negs),
                "IADD3 {lrs} {parts:?} {negs:?} on {r:08x?}"
            );
        }
    }
}

/// `BFI Rd, A, ctl, c[0][off]` (the register-constant form): the control from SrcC, the base from the constant.
/// The interpreter's bank 0 holds 1 in its first three words and 0 at 0x20.
#[test]
fn maxwell_bfi_takes_its_base_from_the_constant() {
    for (off, base) in [(0u64, 1u32), (0x20, 0)] {
        let i = maxwell(
            Op::Bfi,
            Src::RegCBuf,
            &[
                ("Dest", 12),
                ("SrcA", 4),
                ("SrcC", 6),
                ("CbufSlot", 0),
                ("CbufOffset", off / 4),
            ],
        );
        let m = module(&[ok(lower(&i))]);
        for r in int_rows() {
            let (pos, len) = (r[2] & 0xff, (r[2] >> 8) & 0xff);
            let low = if len >= 32 {
                u32::MAX
            } else {
                (1u32 << len) - 1
            };
            let mask = if pos >= 32 { 0 } else { low << pos };
            let put = if pos >= 32 { 0 } else { r[0] << pos };
            let want = (base & !mask) | (put & mask);
            assert_eq!(run(&m, r), want, "BFI c[0][{off:#x}] on {r:08x?}");
        }
    }
}

/// The float the saturating forms give: NaN and anything with the sign bit to +0, from 1 up to 1.
fn sat(x: u32) -> u32 {
    if is_nan(x) || x & 0x8000_0000 != 0 {
        0
    } else if f32::from_bits(x) >= 1.0 {
        0x3f80_0000
    } else {
        x
    }
}

/// `F2F.F32.F32` with an integer rounding and `.SAT`: the rounded value, then saturated.
#[test]
fn maxwell_f2f_saturates_after_rounding() {
    for (mode, f) in [
        (4u64, f32::round_ties_even as fn(f32) -> f32),
        (5, f32::floor),
        (6, f32::ceil),
        (7, f32::trunc),
    ] {
        let i = maxwell(
            Op::F2f,
            Src::Reg,
            &[
                ("Dest", 12),
                ("SrcB", 5),
                ("SrcFmt", 2),
                ("DstFmt", 2),
                ("RoundMode", mode),
                ("Sat", 1),
            ],
        );
        let m = module(&[ok(lower(&i))]);
        for r in float_rows() {
            let x = r[2];
            let want = if is_nan(x) {
                0
            } else {
                sat(f(f32::from_bits(x)).to_bits())
            };
            assert_eq!(
                run(&m, [r[0], x, r[2], 0]),
                want,
                "F2F mode {mode} on {x:08x}"
            );
        }
    }
}

/// `HADD2` with the F32 output is SM86's `HADD2.F32`; the merge outputs write one half of the plain result and
/// keep the destination's other half (here R12 holds R6 first).
#[test]
fn maxwell_hadd2_writes_f32_and_merges_halves() {
    let rows: Vec<[u32; 4]> = int_rows()
        .into_iter()
        .filter(|r| (0..2).all(|k| r[k] & 0x7c00 != 0x7c00 && (r[k] >> 16) & 0x7c00 != 0x7c00))
        .collect();
    let plain = maxwell(
        Op::Hadd2,
        Src::Reg,
        &[("Dest", 12), ("SrcA", 4), ("SrcB", 5)],
    );
    let pm = module(&[ok(lower(&plain))]);
    let mov = ok(lower(&maxwell(
        Op::Mov,
        Src::Reg,
        &[("Dest", 12), ("SrcA", 6), ("QuadMask", 0xf)],
    )));
    for (ofmt, keep) in [(2u64, 0xffff_0000u32), (3, 0xffff)] {
        let i = maxwell(
            Op::Hadd2,
            Src::Reg,
            &[("Dest", 12), ("SrcA", 4), ("SrcB", 5), ("OFmt", ofmt)],
        );
        let m = module(&[mov.clone(), ok(lower(&i))]);
        for r in &rows {
            let want = (r[2] & keep) | (run(&pm, *r) & !keep);
            assert_eq!(run(&m, *r), want, "HADD2 OFmt {ofmt} on {r:08x?}");
        }
    }
    let i = maxwell(
        Op::Hadd2,
        Src::Reg,
        &[("Dest", 12), ("SrcA", 4), ("SrcB", 5), ("OFmt", 1)],
    );
    let m = module(&[ok(lower(&i))]);
    let h = |x: u32| half_to_f32(x as u16);
    for r in &rows {
        let want = (h(r[0]) + h(r[1])).to_bits();
        assert_eq!(run(&m, *r), want, "HADD2.F32 on {r:08x?}");
    }
}

/// A binary16's value as an f32 (exact).
fn half_to_f32(h: u16) -> f32 {
    let s = if h & 0x8000 != 0 { -1.0 } else { 1.0 };
    let e = i32::from(h >> 10 & 0x1f);
    let f = f32::from(h & 0x3ff);
    match e {
        0 => s * f * 2f32.powi(-24),
        31 if f == 0.0 => s * f32::INFINITY,
        31 => f32::NAN,
        e => s * (1.0 + f / 1024.0) * 2f32.powi(e - 15),
    }
}

/// `STL` and `LDL`: stores of 8, 32 and 64 bits read back at their thread-local addresses.
#[test]
fn maxwell_local_memory_reads_back_its_stores() {
    let st = |size: u64, src: u64, off: u64| {
        ok(lower(&maxwell(
            Op::Stl,
            Src::None,
            &[
                ("Dest", src),
                ("SrcA", 255),
                ("LsSize", size),
                ("Imm24", off),
            ],
        )))
    };
    let ld = |size: u64, base: u64, off: u64| {
        ok(lower(&maxwell(
            Op::Ldl,
            Src::None,
            &[
                ("Dest", 12),
                ("SrcA", base),
                ("LsSize", size),
                ("Imm24", off),
            ],
        )))
    };
    let m = module(&[st(4, 5, 0x10), st(0, 4, 0x11), ld(4, 255, 0x10)]);
    let m64 = module(&[st(5, 4, 0x20), ld(4, 255, 0x24)]);
    let mreg = module(&[st(4, 6, 0x30), ld(4, 7, 0x30)]);
    for r in int_rows() {
        assert_eq!(
            run(&m, r),
            (r[1] & !0xff00) | (r[0] & 0xff) << 8,
            "STL.U8 on {r:08x?}"
        );
        assert_eq!(run(&m64, r), r[1], "STL.64 on {r:08x?}");
        assert_eq!(
            run(&mreg, [r[0], r[1], r[2], 0]),
            r[2],
            "LDL [R7] on {r:08x?}"
        );
    }
}

/// Ryujinx's `GetCondition` for test `t` of the flags.
fn cc_ref(t: u64, z: bool, n: bool, c: bool, v: bool) -> bool {
    match t {
        0 => false,
        1 => (n && !z) ^ v,
        2 => !n && z,
        3 => n ^ (z || v),
        4 => !((n ^ v) || z),
        5 => !z,
        6 => !(n ^ v),
        7 => !(n && z),
        8 => n && z,
        9 => n ^ v,
        10 => z,
        11 => (n ^ v) || z,
        12 => !n ^ (v || z),
        13 => n || !z,
        14 => (!n || z) ^ v,
        15 => true,
        16 => !v,
        17 => !c,
        18 => !n,
        19 => z || !c,
        20 => c && !z,
        21 => n,
        22 => c,
        23 => v,
        30 => n || z,
        31 => !(n || z),
        _ => unreachable!(),
    }
}

/// A condition code writer: its name, the instruction and its result on a row.
type Writer = (&'static str, relift_gpu_sm53::Inst, fn([u32; 4]) -> u32);

/// The condition code: `ISET.CC`, `FSET.CC` and `I2I.CC` write the zero and sign flags of their result, and a
/// `CSETP` on each test reads them (the carry and overflow flags stay clear); `IADD.CC` writes the carry that
/// `HS` and `LO` read.
#[test]
fn maxwell_condition_code_tests_read_the_flags_writes_set() {
    let tests: Vec<u64> = (0..32).filter(|t| !(24..=29).contains(t)).collect();
    let mask = tests.iter().fold(0u32, |m, &t| m | 1 << t);
    let fl = flow(mask, true);
    // R12 = 0 where the test holds, else 1.
    let read = |t: u64| {
        vec![
            ok(lower_with(
                &maxwell(
                    Op::Csetp,
                    Src::None,
                    &[
                        ("Ccc", t),
                        ("DestPred", 0),
                        ("DestPredInv", 7),
                        ("SrcPred", 7),
                    ],
                ),
                &fl,
            )),
            ok(lower(&maxwell(
                Op::Sel,
                Src::Imm,
                &[("Dest", 12), ("SrcA", 255), ("Imm20", 1), ("SrcPred", 0)],
            ))),
        ]
    };
    let writers: [Writer; 3] = [
        (
            "ISET.CC NE.U32",
            maxwell(
                Op::Iset,
                Src::Reg,
                &[
                    ("Dest", 13),
                    ("SrcA", 4),
                    ("SrcB", 5),
                    ("IComp", 5),
                    ("Bop", 0),
                    ("SrcPred", 7),
                    ("WriteCC", 1),
                ],
            ),
            |r| if r[0] != r[1] { u32::MAX } else { 0 },
        ),
        (
            "FSET.BF.CC LT",
            maxwell(
                Op::Fset,
                Src::Reg,
                &[
                    ("Dest", 13),
                    ("SrcA", 4),
                    ("SrcB", 5),
                    ("FComp", 1),
                    ("Bop", 0),
                    ("SrcPred", 7),
                    ("BVal", 1),
                    ("WriteCC", 1),
                ],
            ),
            |r| {
                if f32::from_bits(r[0]) < f32::from_bits(r[1]) {
                    0x3f80_0000
                } else {
                    0
                }
            },
        ),
        (
            "I2I.S32.S32.CC",
            maxwell(
                Op::I2i,
                Src::Reg,
                &[
                    ("Dest", 13),
                    ("SrcB", 6),
                    ("IDstFmt", 6),
                    ("ISrcFmt", 6),
                    ("WriteCC", 1),
                ],
            ),
            |r| r[2],
        ),
    ];
    let rows = int_rows();
    for (name, w, res) in &writers {
        let w = ok(lower_with(w, &fl));
        for &t in &tests {
            let mut seq = vec![w.clone()];
            seq.extend(read(t));
            let m = module(&seq);
            for r in &rows {
                let x = res(*r);
                let want = u32::from(!cc_ref(t, x == 0, (x as i32) < 0, false, false));
                assert_eq!(run(&m, *r), want, "{name} then test {t} on {r:08x?}");
            }
        }
    }
    let carry = flow(0, false);
    let iadd = ok(lower_with(
        &maxwell(
            Op::Iadd,
            Src::Reg,
            &[("Dest", 13), ("SrcA", 4), ("SrcB", 5), ("WriteCC", 1)],
        ),
        &carry,
    ));
    for t in [22u64, 17] {
        let mut seq = vec![iadd.clone()];
        seq.push(ok(lower_with(
            &maxwell(
                Op::Csetp,
                Src::None,
                &[
                    ("Ccc", t),
                    ("DestPred", 0),
                    ("DestPredInv", 7),
                    ("SrcPred", 7),
                ],
            ),
            &carry,
        )));
        seq.push(ok(lower(&maxwell(
            Op::Sel,
            Src::Imm,
            &[("Dest", 12), ("SrcA", 255), ("Imm20", 1), ("SrcPred", 0)],
        ))));
        let m = module(&seq);
        for r in &rows {
            let c = u64::from(r[0]) + u64::from(r[1]) > u64::from(u32::MAX);
            assert_eq!(
                run(&m, *r),
                u32::from(!cc_ref(t, false, false, c, false)),
                "IADD.CC test {t} on {r:08x?}"
            );
        }
    }
}

/// `S2R SR_Y_DIRECTION` reads the specialization constant `Y_DIRECTION_SPEC`, whose default is -1.0 (NVN's default
/// lower-left window origin); the runtime sets it from the device's origin mode.
#[test]
fn maxwell_y_direction_is_its_specialization_constant() {
    use relift_gpu_nv::translate::pseudo::Y_DIRECTION_SPEC;
    let i = maxwell(Op::S2r, Src::None, &[("Dest", 12), ("SReg", 0x12)]);
    let seq = [ok(lower(&i))];
    let m = module(&seq);
    for r in int_rows().into_iter().take(4) {
        assert_eq!(run(&m, r), 0xbf80_0000);
    }
    let f = file::load("int");
    let v = f.variants.iter().find(|v| v.label == "IMAD").unwrap();
    let mut p = relift_gpu_sm86::program::parse(&v.code);
    let k = p
        .code
        .iter()
        .position(|d| d.as_ref().is_ok_and(|i| i.mnemonic == "IMAD"))
        .unwrap();
    p.code[k] = Ok(seq[0].clone());
    let s = translate_with(
        &p,
        &Options {
            host: HostProfile::preset("lavapipe").unwrap(),
            ..Options::default()
        },
    )
    .unwrap();
    // OpDecorate <id> SpecId 0x402 on an OpSpecConstant with the bits of -1.0.
    let w = &s.spirv;
    let id = w
        .windows(4)
        .find(|x| x[0] == (4 << 16 | 71) && x[2] == 1 && x[3] == Y_DIRECTION_SPEC)
        .map(|x| x[1])
        .expect("a SpecId decoration");
    assert!(
        w.windows(4)
            .any(|x| x[0] == (4 << 16 | 50) && x[2] == id && x[3] == 0xbf80_0000)
    );
}
