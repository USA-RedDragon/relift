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
use std::collections::HashMap;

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

/// `ICMP Rd, A, B, C`: Rd = A where C cmp 0 holds (signed unless `.U32`), else B, in the register and immediate
/// forms (Ryujinx's EmitIcmp).
#[test]
fn maxwell_icmp_selects_on_its_third_source_against_zero() {
    let holds = |cmp: u64, signed: bool, c: u32| {
        let (lt, eq) = if signed {
            ((c as i32) < 0, c == 0)
        } else {
            (false, c == 0)
        };
        let gt = !lt && !eq;
        match cmp {
            0 => false,
            1 => lt,
            2 => eq,
            3 => lt || eq,
            4 => gt,
            5 => !eq,
            6 => gt || eq,
            _ => true,
        }
    };
    for cmp in 0..8u64 {
        for signed in [false, true] {
            let i = maxwell(
                Op::Icmp,
                Src::Reg,
                &[
                    ("Dest", 12),
                    ("SrcA", 4),
                    ("SrcB", 5),
                    ("SrcC", 6),
                    ("IComp", cmp),
                    ("Signed", u64::from(signed)),
                ],
            );
            let m = module(&[ok(lower(&i))]);
            for r in int_rows() {
                let want = if holds(cmp, signed, r[2]) { r[0] } else { r[1] };
                assert_eq!(run(&m, r), want, "ICMP {cmp} signed {signed} on {r:08x?}");
            }
        }
    }
    // The immediate form: B is the Imm20 sign extended (0xfffff is -1).
    let i = maxwell(
        Op::Icmp,
        Src::Imm,
        &[
            ("Dest", 12),
            ("SrcA", 4),
            ("Imm20", 0xf_ffff),
            ("SrcC", 6),
            ("IComp", 6),
            ("Signed", 1),
        ],
    );
    let m = module(&[ok(lower(&i))]);
    for r in int_rows() {
        let want = if (r[2] as i32) >= 0 { r[0] } else { u32::MAX };
        assert_eq!(run(&m, r), want, "ICMP.GE imm on {r:08x?}");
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

/// `R2P PR, R4.Bk, R5` after `R2P PR, R7, 0x7f`: each of P0 to P6 whose bit in R5 is set takes bit n + 8k of R4
/// and the others keep R7's bit n (Ryujinx's EmitR2p). R12 = 0 where Pn holds, else 1.
#[test]
fn maxwell_r2p_loads_the_masked_predicates_from_the_selected_byte() {
    for k in 0..4u64 {
        for n in 0..7u64 {
            let seq = [
                maxwell(Op::R2p, Src::Imm, &[("SrcA", 7), ("Imm20", 0x7f)]),
                maxwell(
                    Op::R2p,
                    Src::Reg,
                    &[("SrcA", 4), ("SrcB", 5), ("ByteSel", k)],
                ),
                maxwell(
                    Op::Sel,
                    Src::Imm,
                    &[("Dest", 12), ("SrcA", 255), ("Imm20", 1), ("SrcPred", n)],
                ),
            ];
            let m = module(&seq.iter().map(|i| ok(lower(i))).collect::<Vec<_>>());
            for r in int_rows() {
                let p = if r[1] >> n & 1 != 0 {
                    r[0] >> (n + 8 * k) & 1
                } else {
                    r[3] >> n & 1
                };
                assert_eq!(run(&m, r), 1 - p, "R2P .B{k} P{n} on {r:08x?}");
            }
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

// ---- Compute forms: special registers, warp votes, bit counts, shared and global memory, atomics, barriers. ----

/// `MOV Rd, c[0][off]`.
fn movc(d: u64, off: u64) -> Inst {
    ok(lower(&maxwell(
        Op::Mov,
        Src::CBuf,
        &[
            ("Dest", d),
            ("CbufSlot", 0),
            ("CbufOffset", off / 4),
            ("QuadMask", 0xf),
        ],
    )))
}

/// `MOV Rd, Rs`.
fn movr(d: u64, s: u64) -> Inst {
    ok(lower(&maxwell(
        Op::Mov,
        Src::Reg,
        &[("Dest", d), ("SrcA", s), ("QuadMask", 0xf)],
    )))
}

/// The address of the thread's input row (`c[0][0x160]`, R20:R21) and its output slots (`c[0][0x168]`, R22:R23).
fn bases() -> Vec<Inst> {
    vec![
        movc(20, 0x160),
        movc(21, 0x164),
        movc(22, 0x168),
        movc(23, 0x16c),
    ]
}

/// Sign-extends the low `bits` of `v`.
fn sx(v: u32, bits: u32) -> u32 {
    (((v << (32 - bits)) as i32) >> (32 - bits)) as u32
}

/// Lane `k`'s 16 output words of a workgroup run: R12 is the first.
struct Group {
    words: Vec<u32>,
    outs: usize,
}

/// `seq` in place of the recorded IMAD, translated for a workgroup run.
fn group_module(seq: &[Inst]) -> Group {
    group_module_on(seq, HostProfile::preset("lavapipe").unwrap())
}

/// [`group_module`] for `host`.
fn group_module_on(seq: &[Inst], host: HostProfile) -> Group {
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
        host,
        ..Options::default()
    };
    let s = translate_with(&p, &o).unwrap_or_else(|e| panic!("{seq:?}: {e}"));
    Group {
        words: s.spirv,
        outs: v.outs,
    }
}

/// Runs `g` as one workgroup of `n` lanes (`n` of x, a multiple of 32), lane `k` reading `rows[k]`, with the
/// workgroup id `group` (its x 0: the wrapper indexes rows by the global x). Gives each lane's R12.
fn run_group(g: &Group, n: u32, group: [u32; 3], rows: &[[u32; 4]]) -> Vec<u32> {
    use relift_gpu_nv::translate::{
        GUEST_MEMORY_SET, POOL_ARRAY_BINDING, POOL_SET, POOL_TABLE_BINDING, POOL_TABLE_FIRST,
        POOL_TABLE_STRIDE, TRACE_BINDING,
    };
    use relift_gpu_spvi::group::run_workgroup;
    use relift_gpu_spvi::{Env, Memory, specialize};
    assert_eq!(rows.len(), n as usize);
    assert_eq!(group[0], 0);
    let (cbuf, inp, out, pool) = (super::CBUF, super::IN, super::OUT, super::POOL_TABLE);
    let mut words = g.words.clone();
    for (k, v) in [n, 1, 1].into_iter().enumerate() {
        assert!(
            specialize(&mut words, k as u32, v),
            "workgroup size spec {k}"
        );
    }
    let mut cb = vec![0u8; 0x10000];
    for (k, v) in [n, 1, 1].into_iter().enumerate() {
        cb[4 * k..4 * k + 4].copy_from_slice(&v.to_le_bytes());
    }
    cb[0x160..0x168].copy_from_slice(&inp.to_le_bytes());
    cb[0x168..0x170].copy_from_slice(&out.to_le_bytes());
    let input: Vec<u8> = rows
        .iter()
        .flatten()
        .flat_map(|x| x.to_le_bytes())
        .collect();
    let out_bytes = 64 * n as usize;
    let (mut uniforms, table) = super::base_bindings(&cb);
    let mut pool_table = vec![0u8; 4 * (POOL_TABLE_FIRST + 2 * POOL_TABLE_STRIDE) as usize];
    let mut arrays = HashMap::new();
    pool_table[..4].copy_from_slice(&2u32.to_le_bytes());
    for (k, (at, size)) in [(inp, input.len() as u32), (out, out_bytes as u32)]
        .into_iter()
        .enumerate()
    {
        let w = 4 * (POOL_TABLE_FIRST + POOL_TABLE_STRIDE * k as u32) as usize;
        pool_table[w..w + 8].copy_from_slice(&at.to_le_bytes());
        pool_table[w + 8..w + 12].copy_from_slice(&size.to_le_bytes());
        arrays.insert((POOL_SET, POOL_ARRAY_BINDING, k as u64), at);
    }
    uniforms.insert((POOL_SET, POOL_TABLE_BINDING), pool);
    uniforms.insert((GUEST_MEMORY_SET, TRACE_BINDING), super::TRACE);
    let mem = Memory {
        regions: vec![
            (cbuf, cb),
            (inp, input),
            (out, vec![0; out_bytes]),
            (super::BASE_TABLE, table),
            (pool, pool_table),
            (super::TRACE, vec![]),
        ],
    };
    let env = Env {
        denorm: Denorm::Preserve,
        canonical_nan: false,
        mul_zero_positive: false,
        uniforms,
        arrays,
        io: Default::default(),
        local_id: [0; 3],
        group_id: group,
        local_index: 0,
        subgroup_size: 32,
        fold_identity: true,
        images: HashMap::new(),
        log_stores: false,
    };
    let mut done = run_workgroup(
        &words,
        &env,
        &Memory::default(),
        mem,
        [n, 1, 1],
        32,
        10_000_000,
    )
    .unwrap_or_else(|f| panic!("invocation {} failed: {}", f.invocation, f.message));
    let _ = g.outs;
    (0..n as u64)
        .map(|k| done.mem.read(out + 64 * k, 4) as u32)
        .collect()
}

/// Rows for a workgroup of `n` lanes, varied per lane.
fn lane_rows(n: usize, seed: u32) -> Vec<[u32; 4]> {
    let mut x = seed | 1;
    let mut next = || {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        x
    };
    (0..n).map(|_| [next(), next(), next(), next()]).collect()
}

/// `S2R` of the lane id, the thread and workgroup ids and the lane masks reads what Ryujinx's S2r and the SM86
/// registers give: lane k of a 64-lane workgroup is thread k, lane k % 32 of its warp.
#[test]
fn maxwell_s2r_reads_the_compute_ids_and_lane_masks() {
    let rows = lane_rows(64, 7);
    let group = [0, 5, 9];
    type IdRef = fn(u32, [u32; 3]) -> u32;
    let cases: [(u64, IdRef); 12] = [
        (0, |k, _| k % 32),
        (33, |k, _| k),
        (34, |_, _| 0),
        (35, |_, _| 0),
        (37, |_, g| g[0]),
        (38, |_, g| g[1]),
        (39, |_, g| g[2]),
        (56, |k, _| 1 << (k % 32)),
        (57, |k, _| (1u32 << (k % 32)) - 1),
        (58, |k, _| ((1u64 << (k % 32 + 1)) - 1) as u32),
        (59, |k, _| !(((1u64 << (k % 32 + 1)) - 1) as u32)),
        (60, |k, _| !((1u32 << (k % 32)) - 1)),
    ];
    for (sr, want) in cases {
        let g = group_module(&[ok(lower(&maxwell(
            Op::S2r,
            Src::None,
            &[("Dest", 12), ("SReg", sr)],
        )))]);
        let got = run_group(&g, 64, group, &rows);
        for (k, r) in got.iter().enumerate() {
            assert_eq!(*r, want(k as u32, group), "S2R {sr:#x} lane {k}");
        }
    }
}

/// `VOTE.mode Rd, Pd, Ps`: the ballot of Ps over the warp in Rd and the vote in Pd (ALL, ANY, EQ), each lane's
/// predicate from its row (`ISETP.LT.U32 P0, R4, R5`), possibly inverted. The interpreter has no subgroup votes,
/// so the program is translated for a host without subgroups, whose warps the translator keeps in workgroup memory
/// (`WarpPath::Shared`); SM86 VOTE on host subgroups has its own known answers.
#[test]
fn maxwell_vote_takes_the_warp_ballot_and_vote() {
    let shared = || HostProfile {
        warp_compute: relift_gpu_nv::translate::Warp::Absent,
        ..HostProfile::preset("lavapipe").unwrap()
    };
    let mut rows = lane_rows(64, 11);
    // The second warp: every lane true, so ALL and EQ hold there.
    for r in &mut rows[32..] {
        r[0] = 1;
        r[1] = 2;
    }
    let isetp = ok(lower(&maxwell(
        Op::Isetp,
        Src::Reg,
        &[
            ("SrcA", 4),
            ("SrcB", 5),
            ("IComp", 1),
            ("Bop", 0),
            ("SrcPred", 7),
            ("DestPred", 0),
            ("DestPredInv", 7),
        ],
    )));
    let p = |r: &[u32; 4]| r[0] < r[1];
    for mode in 0..3u64 {
        for inv in [0, 1] {
            let vote = |dest: u64, vp: u64| {
                ok(lower(&maxwell(
                    Op::Vote,
                    Src::None,
                    &[
                        ("Dest", dest),
                        ("VpDest", vp),
                        ("SrcPred", 0),
                        ("SrcPredInv", inv),
                        ("VoteMode", mode),
                    ],
                )))
            };
            let sel = ok(lower(&maxwell(
                Op::Sel,
                Src::Imm,
                &[("Dest", 12), ("SrcA", 255), ("Imm20", 1), ("SrcPred", 1)],
            )));
            let ballot = run_group(
                &group_module_on(&[isetp.clone(), vote(12, 7)], shared()),
                64,
                [0; 3],
                &rows,
            );
            let voted = run_group(
                &group_module_on(&[isetp.clone(), vote(255, 1), sel], shared()),
                64,
                [0; 3],
                &rows,
            );
            for w in 0..2 {
                let lanes = &rows[32 * w..32 * w + 32];
                let bits: Vec<bool> = lanes.iter().map(|r| p(r) != (inv == 1)).collect();
                let mask = bits
                    .iter()
                    .enumerate()
                    .fold(0u32, |m, (k, b)| m | (u32::from(*b) << k));
                let v = match mode {
                    0 => bits.iter().all(|b| *b),
                    1 => bits.iter().any(|b| *b),
                    _ => bits.iter().all(|b| *b == bits[0]),
                };
                for k in 0..32 {
                    assert_eq!(
                        ballot[32 * w + k],
                        mask,
                        "VOTE {mode} inv {inv} ballot, warp {w}"
                    );
                    // SEL R12, RZ, 1, P1: 0 where the vote holds, else 1.
                    assert_eq!(
                        voted[32 * w + k],
                        u32::from(!v),
                        "VOTE {mode} inv {inv}, warp {w}"
                    );
                }
            }
        }
    }
}

/// Maxwell's FLO: the most significant set bit of the source (signed: of the first bit that differs from the
/// sign), 0xffffffff for none, with `.SH` 31 less it; bit 40 inverts the source first.
fn flo_ref(x: u32, signed: bool, sh: bool, inv: bool) -> u32 {
    let x = if inv { !x } else { x };
    let y = if signed && (x as i32) < 0 { !x } else { x };
    if y == 0 {
        return u32::MAX;
    }
    let msb = 31 - y.leading_zeros();
    if sh { 31 - msb } else { msb }
}

#[test]
fn maxwell_flo_and_popc_count_the_bits_of_the_maybe_inverted_source() {
    let rows = int_rows();
    for (signed, sh, inv) in [
        (false, false, false),
        (false, false, true),
        (false, true, false),
        (false, true, true),
        (true, false, false),
        (true, false, true),
    ] {
        let i = maxwell(
            Op::Flo,
            Src::Reg,
            &[
                ("Dest", 12),
                ("SrcB", 5),
                ("Signed", u64::from(signed)),
                ("Sh", u64::from(sh)),
                ("NegB", u64::from(inv)),
            ],
        );
        let m = module(&[ok(lower(&i))]);
        for r in &rows {
            assert_eq!(
                run(&m, *r),
                flo_ref(r[1], signed, sh, inv),
                "FLO {signed} {sh} {inv} on {r:08x?}"
            );
        }
    }
    for inv in [0, 1] {
        let m = module(&[ok(lower(&maxwell(
            Op::Popc,
            Src::Reg,
            &[("Dest", 12), ("SrcB", 6), ("NegB", inv)],
        )))]);
        for r in &rows {
            let x = if inv == 1 { !r[2] } else { r[2] };
            assert_eq!(run(&m, *r), x.count_ones(), "POPC inv {inv} on {r:08x?}");
        }
    }
    // The constant and immediate forms read c[0][0x160] (the low word of the input address) and Imm20.
    let m = module(&[ok(lower(&maxwell(
        Op::Popc,
        Src::Imm,
        &[("Dest", 12), ("Imm20", 0x8_0f0f)],
    )))]);
    assert_eq!(run(&m, [0; 4]), 0xfff8_0f0fu32.count_ones());
    let m = module(&[ok(lower(&maxwell(
        Op::Flo,
        Src::CBuf,
        &[("Dest", 12), ("CbufSlot", 0), ("CbufOffset", 0x164 / 4)],
    )))]);
    assert_eq!(
        run(&m, [0; 4]),
        flo_ref((super::IN >> 32) as u32, true, false, false)
    );
}

/// `LDG.E` of every size from the thread's input row: the loaded words, sign- or zero-extended for the small
/// sizes; size 7 (UB128) loads the same four words as B128. `STG.E` of each size writes back what `LDG` reads.
#[test]
fn maxwell_global_loads_and_stores_of_every_size() {
    let rows = int_rows();
    let ldg = |d: u64, size: u64, off: u64, base: u64| {
        ok(lower(&maxwell(
            Op::Ldg,
            Src::None,
            &[
                ("Dest", d),
                ("SrcA", base),
                ("LsSize", size),
                ("Imm24", off),
                ("E", 1),
            ],
        )))
    };
    let stg = |s: u64, size: u64, off: u64| {
        ok(lower(&maxwell(
            Op::Stg,
            Src::None,
            &[
                ("Dest", s),
                ("SrcA", 22),
                ("LsSize", size),
                ("Imm24", off),
                ("E", 1),
            ],
        )))
    };
    for (size, off, want) in [
        (
            0u64,
            1u64,
            (|r: [u32; 4]| (r[0] >> 8) & 0xff) as fn([u32; 4]) -> u32,
        ),
        (1, 3, |r| sx(r[0] >> 24, 8)),
        (2, 2, |r| r[0] >> 16),
        (3, 6, |r| sx(r[1] >> 16, 16)),
        (4, 8, |r| r[2]),
    ] {
        let mut seq = bases();
        seq.push(ldg(12, size, off, 20));
        let m = module(&seq);
        for r in &rows {
            assert_eq!(
                run(&m, *r),
                want(*r),
                "LDG size {size} at {off} on {r:08x?}"
            );
        }
    }
    for size in [5u64, 6, 7] {
        let n = if size == 5 { 2 } else { 4 };
        for w in 0..n {
            let mut seq = bases();
            seq.push(ldg(24, size, 0, 20));
            seq.push(movr(12, 24 + w));
            let m = module(&seq);
            for r in &rows {
                assert_eq!(
                    run(&m, *r),
                    r[w as usize],
                    "LDG size {size} word {w} on {r:08x?}"
                );
            }
        }
    }
    // Stores: the row's words to the output slot past R12's, read back.
    for (size, n) in [(4u64, 1u64), (5, 2), (6, 4)] {
        for w in 0..n {
            let mut seq = bases();
            seq.push(stg(4, size, 0x20));
            seq.push(ldg(12, 4, 0x20 + 4 * w, 22));
            let m = module(&seq);
            for r in &rows {
                assert_eq!(
                    run(&m, *r),
                    r[w as usize],
                    "STG size {size} word {w} on {r:08x?}"
                );
            }
        }
    }
    for (size, want) in [
        (
            0u64,
            (|r: [u32; 4]| (r[1] & !0xff) | (r[0] & 0xff)) as fn([u32; 4]) -> u32,
        ),
        (2, |r| (r[1] & !0xffff) | (r[0] & 0xffff)),
    ] {
        let mut seq = bases();
        seq.push(stg(5, 4, 0x20));
        seq.push(stg(4, size, 0x20));
        seq.push(ldg(12, 4, 0x20, 22));
        let m = module(&seq);
        for r in &rows {
            assert_eq!(run(&m, *r), want(*r), "STG size {size} on {r:08x?}");
        }
    }
}

/// `STS` then `LDS` of every size at a shared address, in one lane; across lanes, each lane's word read back by
/// its neighbour after `BAR.SYNC 0`.
#[test]
fn maxwell_shared_memory_and_the_barrier() {
    let rows = int_rows();
    let sts = |s: u64, size: u64, a: u64, off: u64| {
        ok(lower(&maxwell(
            Op::Sts,
            Src::None,
            &[("Dest", s), ("SrcA", a), ("LsSize", size), ("Imm24", off)],
        )))
    };
    let lds = |d: u64, size: u64, a: u64, off: u64, u: u64| {
        ok(lower(&maxwell(
            Op::Lds,
            Src::None,
            &[
                ("Dest", d),
                ("SrcA", a),
                ("LsSize", size),
                ("Imm24", off),
                ("U", u),
            ],
        )))
    };
    for (size, want) in [
        (0u64, (|r: [u32; 4]| r[0] & 0xff) as fn([u32; 4]) -> u32),
        (1, |r| sx(r[0], 8)),
        (2, |r| r[0] & 0xffff),
        (3, |r| sx(r[0], 16)),
        (4, |r| r[0]),
    ] {
        let seq = [sts(4, size, 255, 0x40), lds(12, size, 255, 0x40, 1)];
        let m = module(&seq);
        for r in &rows {
            assert_eq!(run(&m, *r), want(*r), "STS/LDS size {size} on {r:08x?}");
        }
    }
    for (size, n) in [(5u64, 2u64), (6, 4)] {
        for w in 0..n {
            let seq = [
                sts(4, size, 255, 0x10),
                lds(24, size, 255, 0x10, 0),
                movr(12, 24 + w),
            ];
            let m = module(&seq);
            for r in &rows {
                assert_eq!(
                    run(&m, *r),
                    r[w as usize],
                    "STS/LDS size {size} word {w} on {r:08x?}"
                );
            }
        }
    }
    // Lane k stores its R4 at 4k; after the barrier it reads lane (k + 1) % 64's.
    let s2r = ok(lower(&maxwell(
        Op::S2r,
        Src::None,
        &[("Dest", 30), ("SReg", 33)],
    )));
    let shl = ok(lower(&maxwell(
        Op::Shl,
        Src::Imm,
        &[("Dest", 31), ("SrcA", 30), ("Imm20", 2)],
    )));
    let next = ok(lower(&maxwell(
        Op::Iadd,
        Src::Imm32,
        &[("Dest", 32), ("SrcA", 31), ("Imm32", 4)],
    )));
    let wrap = ok(lower(&maxwell(
        Op::Lop,
        Src::Imm32,
        &[("Dest", 32), ("SrcA", 32), ("Imm32", 0xff), ("LogicOp", 0)],
    )));
    let bar = ok(lower(&maxwell(
        Op::Bar,
        Src::None,
        &[("SrcA", 0), ("AFixBar", 1), ("Imm12", 0xff), ("SrcPred", 7)],
    )));
    let g = group_module(&[
        s2r,
        shl,
        next,
        wrap,
        sts(4, 4, 31, 0),
        bar,
        lds(12, 4, 32, 0, 0),
    ]);
    let lrows = lane_rows(64, 23);
    let got = run_group(&g, 64, [0; 3], &lrows);
    for k in 0..64 {
        assert_eq!(got[k], lrows[(k + 1) % 64][0], "lane {k} after the barrier");
    }
}

/// PTX's `atom` operations on 32-bit words: the new value from the old one and the operand.
fn atom32(op: u64, signed: bool, old: u32, b: u32) -> u32 {
    match op {
        0 => old.wrapping_add(b),
        1 if signed => (old as i32).min(b as i32) as u32,
        1 => old.min(b),
        2 if signed => (old as i32).max(b as i32) as u32,
        2 => old.max(b),
        3 => {
            if old >= b {
                0
            } else {
                old + 1
            }
        }
        4 => {
            if old == 0 || old > b {
                b
            } else {
                old - 1
            }
        }
        5 => old & b,
        6 => old | b,
        7 => old ^ b,
        _ => b,
    }
}

/// `ATOMS.op.type Rd, [Ra+imm], Rb` on a word `STS` set: the old value in Rd and the new one in memory, for every
/// operation and both 32-bit types; and 64 lanes each adding one to one word see every old value from 0 to 63
/// once.
#[test]
fn maxwell_shared_atomics_apply_every_operation() {
    let rows = int_rows();
    let sts = ok(lower(&maxwell(
        Op::Sts,
        Src::None,
        &[("Dest", 4), ("SrcA", 255), ("LsSize", 4), ("Imm24", 0x30)],
    )));
    let lds = ok(lower(&maxwell(
        Op::Lds,
        Src::None,
        &[("Dest", 12), ("SrcA", 255), ("LsSize", 4), ("Imm24", 0x30)],
    )));
    for op in 0..9u64 {
        for size in [0u64, 1] {
            let atoms = |d: u64| {
                ok(lower(&maxwell(
                    Op::Atoms,
                    Src::None,
                    &[
                        ("Dest", d),
                        ("SrcA", 255),
                        ("SrcB", 5),
                        ("Imm22", 0x30 / 4),
                        ("AtomsSize", size),
                        ("AtomOp", op),
                    ],
                )))
            };
            let old = module(&[sts.clone(), atoms(12)]);
            let new = module(&[sts.clone(), atoms(13), lds.clone()]);
            for r in &rows {
                assert_eq!(run(&old, *r), r[0], "ATOMS {op} {size} old on {r:08x?}");
                assert_eq!(
                    run(&new, *r),
                    atom32(op, size == 1, r[0], r[1]),
                    "ATOMS {op} {size} new on {r:08x?}"
                );
            }
        }
    }
    let one = ok(lower(&maxwell(
        Op::Mov,
        Src::Imm32,
        &[("Dest", 5), ("Imm32", 1), ("QuadMask", 0xf)],
    )));
    let add = ok(lower(&maxwell(
        Op::Atoms,
        Src::None,
        &[
            ("Dest", 12),
            ("SrcA", 255),
            ("SrcB", 5),
            ("Imm22", 0),
            ("AtomOp", 0),
        ],
    )));
    let got = run_group(&group_module(&[one, add]), 64, [0; 3], &lane_rows(64, 5));
    let mut seen = got.clone();
    seen.sort_unstable();
    assert_eq!(seen, (0..64).collect::<Vec<u32>>(), "64 shared adds");
}

/// `ATOM.E.op.type Rd, [Ra+imm], Rb` and `RED.E.op.type [Ra+imm], Rb` on a global word `STG` set: the old value
/// and the new one, for every operation of the 32-bit types, ADD.F32.FTZ.RN, and the 64-bit types' operations
/// on register pairs; 64 lanes adding one to one word through `RED` leave 64.
#[test]
fn maxwell_global_atomics_apply_every_operation() {
    let rows = int_rows();
    let stg = |s: u64, size: u64| {
        ok(lower(&maxwell(
            Op::Stg,
            Src::None,
            &[
                ("Dest", s),
                ("SrcA", 22),
                ("LsSize", size),
                ("Imm24", 0x20),
                ("E", 1),
            ],
        )))
    };
    let ldg = |d: u64| {
        ok(lower(&maxwell(
            Op::Ldg,
            Src::None,
            &[
                ("Dest", d),
                ("SrcA", 22),
                ("LsSize", 4),
                ("Imm24", 0x20),
                ("E", 1),
            ],
        )))
    };
    let atom = |d: u64, op: u64, size: u64, b: u64| {
        ok(lower(&maxwell(
            Op::Atom,
            Src::None,
            &[
                ("Dest", d),
                ("SrcA", 22),
                ("SrcB", b),
                ("Imm20", 0x20),
                ("Size", size),
                ("Op", op),
                ("E", 1),
            ],
        )))
    };
    let red = |op: u64, size: u64| {
        ok(lower(&maxwell(
            Op::Red,
            Src::None,
            &[
                ("SrcB", 5),
                ("SrcA", 22),
                ("Imm20", 0x20),
                ("RedSize", size),
                ("RedOp", op),
                ("E", 1),
            ],
        )))
    };
    for op in 0..9u64 {
        for size in [0u64, 1] {
            let mut old = bases();
            old.extend([stg(4, 4), atom(12, op, size, 5)]);
            let mut new = bases();
            new.extend([stg(4, 4), atom(13, op, size, 5), ldg(12)]);
            let (old, new) = (module(&old), module(&new));
            let reduced = (op < 8).then(|| {
                let mut v = bases();
                v.extend([stg(4, 4), red(op, size), ldg(12)]);
                module(&v)
            });
            for r in &rows {
                let want = atom32(op, size == 1, r[0], r[1]);
                assert_eq!(run(&old, *r), r[0], "ATOM {op} {size} old on {r:08x?}");
                assert_eq!(run(&new, *r), want, "ATOM {op} {size} new on {r:08x?}");
                if let Some(m) = &reduced {
                    assert_eq!(run(m, *r), want, "RED {op} {size} on {r:08x?}");
                }
            }
        }
    }
    // ADD.F32.FTZ.RN: the sum rounded to nearest, a denormal operand or result flushed to zero.
    let mut seq = bases();
    seq.extend([stg(4, 4), atom(13, 0, 3, 5), ldg(12)]);
    let m = module(&seq);
    let ftz = |x: f32| {
        if x.is_subnormal() {
            0.0f32.copysign(x)
        } else {
            x
        }
    };
    for r in float_rows() {
        let (a, b) = (ftz(f32::from_bits(r[0])), ftz(f32::from_bits(r[1])));
        let want = ftz(a + b);
        let got = run(&m, r);
        assert!(
            got == want.to_bits() || (is_nan(got) && want.is_nan()),
            "ATOM.ADD.F32 on {r:08x?}: {got:08x} want {:08x}",
            want.to_bits()
        );
    }
    // 64-bit: R4:R5 the old pair, R6:R7 the operand.
    for (op, size) in [
        (0u64, 2u64),
        (1, 2),
        (2, 2),
        (5, 2),
        (6, 2),
        (7, 2),
        (8, 2),
        (1, 5),
        (2, 5),
        (0, 5),
    ] {
        for w in 0..2u64 {
            let mut seq = bases();
            seq.extend([stg(4, 5), atom(14, op, size, 6), movr(12, 14 + w)]);
            let old = module(&seq);
            let mut seq = bases();
            seq.extend([stg(4, 5), atom(14, op, size, 6)]);
            seq.push(ok(lower(&maxwell(
                Op::Ldg,
                Src::None,
                &[
                    ("Dest", 12),
                    ("SrcA", 22),
                    ("LsSize", 4),
                    ("Imm24", 0x20 + 4 * w),
                    ("E", 1),
                ],
            ))));
            let new = module(&seq);
            for r in &rows {
                let a = u64::from(r[0]) | (u64::from(r[1]) << 32);
                let b = u64::from(r[2]) | (u64::from(r[3]) << 32);
                let n = match op {
                    0 => a.wrapping_add(b),
                    1 if size == 5 => (a as i64).min(b as i64) as u64,
                    1 => a.min(b),
                    2 if size == 5 => (a as i64).max(b as i64) as u64,
                    2 => a.max(b),
                    5 => a & b,
                    6 => a | b,
                    7 => a ^ b,
                    _ => b,
                };
                assert_eq!(
                    run(&old, *r),
                    (a >> (32 * w)) as u32,
                    "ATOM {op} {size} old word {w}"
                );
                assert_eq!(
                    run(&new, *r),
                    (n >> (32 * w)) as u32,
                    "ATOM {op} {size} new word {w}"
                );
            }
        }
    }
    // Every lane of a workgroup adds one to lane 0's slot past R12.
    let mut seq = bases();
    seq.push(ok(lower(&maxwell(
        Op::Mov,
        Src::Imm32,
        &[("Dest", 5), ("Imm32", 1), ("QuadMask", 0xf)],
    ))));
    seq.push(red(0, 0));
    seq.push(ok(lower(&maxwell(
        Op::Bar,
        Src::None,
        &[("SrcA", 0), ("AFixBar", 1), ("Imm12", 0xff), ("SrcPred", 7)],
    ))));
    seq.push(ldg(12));
    let g = group_module(&seq);
    let got = run_group(&g, 64, [0; 3], &lane_rows(64, 3));
    assert!(
        got.iter().all(|x| *x == 64),
        "64 global reductions: {got:?}"
    );
}

/// Ryujinx's `SetIaddFlags` for `d = a + b (+ carry)`: zero (and-ed with the old zero flag for `.X`), sign,
/// carry, overflow.
fn iadd_flags(a: u32, b: u32, x: bool, cin: bool, zin: bool) -> (u32, [bool; 4]) {
    let d = a.wrapping_add(b).wrapping_add(u32::from(x && cin));
    let c = if x { d < a || (d == a && cin) } else { d < a };
    let v = ((d ^ a) & !(a ^ b)) >> 31 == 1;
    let z = d == 0 && (!x || zin);
    (d, [z, (d as i32) < 0, c, v])
}

/// `IADD.CC` in a program that reads the zero, sign or overflow flag sets all four flags (Ryujinx's
/// `SetIaddFlags`), and `IADD.X.CC` after it chains the carry and the zero flag; every condition code test then
/// reads them.
#[test]
fn maxwell_iadd_cc_sets_every_flag_where_a_program_reads_them() {
    let rows = int_rows();
    let tests: Vec<u64> = (1..15).chain(16..24).chain(30..32).collect();
    let mask = tests.iter().fold(0u32, |m, t| m | (1 << t));
    let fl = flow(mask, true);
    let iadd = |d: u64, a: u64, b: u64, x: u64| {
        ok(lower_with(
            &maxwell(
                Op::Iadd,
                Src::Reg,
                &[
                    ("Dest", d),
                    ("SrcA", a),
                    ("SrcB", b),
                    ("WriteCC", 1),
                    ("X", x),
                ],
            ),
            &fl,
        ))
    };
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
    for &t in &tests {
        let mut one = vec![iadd(13, 4, 5, 0)];
        one.extend(read(t));
        let mut two = vec![iadd(13, 4, 5, 0), iadd(14, 6, 7, 1)];
        two.extend(read(t));
        let (one, two) = (module(&one), module(&two));
        for r in &rows {
            let (_, f1) = iadd_flags(r[0], r[1], false, false, false);
            let want = u32::from(!cc_ref(t, f1[0], f1[1], f1[2], f1[3]));
            assert_eq!(run(&one, *r), want, "IADD.CC then test {t} on {r:08x?}");
            let (_, f2) = iadd_flags(r[2], r[3], true, f1[2], f1[0]);
            let want = u32::from(!cc_ref(t, f2[0], f2[1], f2[2], f2[3]));
            assert_eq!(run(&two, *r), want, "IADD.X.CC then test {t} on {r:08x?}");
        }
    }
    // The sums themselves.
    let m = module(&[iadd(13, 4, 5, 0), iadd(12, 6, 7, 1)]);
    for r in &rows {
        let (_, f1) = iadd_flags(r[0], r[1], false, false, false);
        assert_eq!(run(&m, *r), iadd_flags(r[2], r[3], true, f1[2], f1[0]).0);
    }
}

/// Ryujinx's `Vmnmx` (see the lowering): the selected parts extended, their maximum (`mx`) or minimum, then the
/// secondary operation with C.
fn vmnmx_ref([a, b, c]: [u32; 3], (asel, bsel): (u64, u64), mx: bool, vop: u64, ds: bool) -> u32 {
    let ext = |v: u32, sel: u64| -> i64 {
        let signed = sel & 8 != 0;
        let (at, w) = match sel & 7 {
            s @ 0..=3 => (8 * s as u32, 8),
            s @ 4..=5 => (16 * (s as u32 - 4), 16),
            _ => (0, 32),
        };
        let x = if w == 32 {
            v
        } else {
            (v >> at) & ((1 << w) - 1)
        };
        if signed {
            i64::from(sx(x, w) as i32)
        } else {
            i64::from(x)
        }
    };
    let (x, y) = (ext(a, asel), ext(b, bsel));
    let r = (if mx { x.max(y) } else { x.min(y) }) as u32;
    let ins = |at: u32, w: u32| {
        let m = (((1u64 << w) - 1) as u32) << at;
        (c & !m) | ((r << at) & m)
    };
    match vop {
        0 => ins(16, 16),
        1 => ins(0, 16),
        2 => ins(0, 8),
        3 => ins(16, 8),
        4 => r.wrapping_add(c),
        5 if ds => (r as i32).min(c as i32) as u32,
        5 => r.min(c),
        6 if ds => (r as i32).max(c as i32) as u32,
        _ => r.max(c),
    }
}

#[test]
fn maxwell_vmnmx_selects_compares_and_combines() {
    let rows = int_rows();
    for (asel, bsel) in [
        (6u64, 6u64),
        (14, 14),
        (0, 3),
        (9, 10),
        (4, 5),
        (13, 12),
        (14, 8),
    ] {
        for mx in [0u64, 1] {
            for vop in 0..7u64 {
                for ds in [0u64, 1] {
                    let i = maxwell(
                        Op::Vmnmx,
                        Src::None,
                        &[
                            ("Dest", 12),
                            ("SrcA", 4),
                            ("SrcB", 5),
                            ("SrcC", 6),
                            ("ASelect", asel),
                            ("BSelect", bsel),
                            ("Mn", mx),
                            ("VideoOp", vop),
                            ("DFormat", ds),
                            ("BVideo", 1),
                        ],
                    );
                    let m = module(&[ok(lower(&i))]);
                    for r in &rows {
                        let want =
                            vmnmx_ref([r[0], r[1], r[2]], (asel, bsel), mx == 1, vop, ds == 1);
                        assert_eq!(
                            run(&m, *r),
                            want,
                            "VMNMX {asel} {bsel} mx {mx} op {vop} ds {ds} on {r:08x?}"
                        );
                    }
                }
            }
        }
    }
    // The immediate B: Imm16, sign-extended where B's select is signed.
    for (bsign, imm) in [(0u64, 0x8001u64), (8, 0x8001), (8, 0x0002)] {
        let i = maxwell(
            Op::Vmnmx,
            Src::None,
            &[
                ("Dest", 12),
                ("SrcA", 4),
                ("Imm16", imm),
                ("SrcC", 6),
                ("ASelect", 6 | bsign),
                ("BSelect", bsign),
                ("Mn", 1),
                ("VideoOp", 6),
                ("DFormat", 1),
            ],
        );
        let m = module(&[ok(lower(&i))]);
        let b = if bsign != 0 {
            sx(imm as u32, 16)
        } else {
            imm as u32
        };
        for r in &rows {
            let want = vmnmx_ref([r[0], b, r[2]], (6 | bsign, 6 | bsign), true, 6, true);
            assert_eq!(
                run(&m, *r),
                want,
                "VMNMX imm {imm:#x} sign {bsign} on {r:08x?}"
            );
        }
    }
}
