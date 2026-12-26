//! Known-answer tests of the reference interpreter: every vector and
//! scalar opcode, each scalar special case, operand modifiers and the
//! legacy multiply, exports, a vertex transformed by a constant matrix, a
//! pixel shader with a fake texture fetch, predication, kills, loops with
//! `aL`, calls, jumps, bool-conditional execs, `a0` addressing and the
//! stops.

use crate::common::*;
use relift_gpu_xenos::interp::{
    Fetcher, Inputs, NoFetch, Outcome, Stop, VertexAddress, exp2, legacy_mul, log2, recip,
    recip_sqrt, run,
};
use relift_gpu_xenos::isa::{Export, FetchOp, ScalarOp, TextureFetch, VectorOp, VertexFetch};
use relift_gpu_xenos::{Program, Stage, decode};
use std::collections::BTreeSet;

fn prog(cf: &[u64], slots: &[[u32; 3]], stage: Stage) -> Program {
    let w = program(cf, slots);
    decode(&w, stage).unwrap_or_else(|e| panic!("{w:08x?}: {e}"))
}

/// One `EXEC_END` of `slots`: slot `k` is a fetch where bit `k` of `fetch`
/// is set, else ALU.
fn straight(slots: &[[u32; 3]], fetch: u64, stage: Stage) -> Program {
    let seq = (0..slots.len()).fold(0, |s, k| s | ((fetch >> k) & 1) << (2 * k));
    prog(&[exec(2, 1, slots.len() as u64, seq)], slots, stage)
}

fn go(p: &Program, inp: &Inputs<'_>) -> Outcome {
    run(p, inp, &mut NoFetch).unwrap_or_else(|e| panic!("{e}"))
}

fn consts(c: &[[f32; 4]]) -> Inputs<'_> {
    Inputs {
        consts: c,
        ..Inputs::default()
    }
}

/// A vector op on C0, C1, C2 into R0, scalar `RETAIN_PREV` writing nothing.
fn vop(op: u32) -> [u32; 3] {
    AluW {
        temp: [0, 0, 0],
        reg: [0, 1, 2],
        smask: 0,
        ..AluW::op(op, 50)
    }
    .words()
}

/// A scalar op on C0 (`a` = C0.w, `b` = C0.x) into R4.x, no vector write.
fn sop(op: u32) -> [u32; 3] {
    AluW {
        temp: [0, 0, 0],
        reg: [0, 0, 0],
        vmask: 0,
        ..AluW::op(0, op)
    }
    .words()
}

/// `R[dst] = C[k]` (as `MAXv C[k], C[k]`).
fn set(dst: u32, k: u32) -> [u32; 3] {
    AluW {
        temp: [0, 0, 0],
        reg: [k, k, k],
        vdst: dst,
        smask: 0,
        ..AluW::op(VectorOp::Max.bits(), 50)
    }
    .words()
}

fn bits4(v: [f32; 4]) -> [u32; 4] {
    v.map(f32::to_bits)
}

/// Runs scalar `op` with `a`, `b` and the previous scalar result `ps`;
/// returns R4.x and the outcome.
fn scalar(op: ScalarOp, a: f32, b: f32, ps: f32) -> (f32, Outcome) {
    let c = [[b, 0.0, 0.0, a], [ps, 0.0, 0.0, ps]];
    let set_ps = AluW {
        temp: [0, 0, 0],
        reg: [1, 1, 1],
        vmask: 0,
        smask: 0,
        ..AluW::op(0, ScalarOp::Maxs.bits())
    }
    .words();
    let p = straight(&[set_ps, sop(op.bits())], 0, Stage::Pixel);
    let o = go(&p, &consts(&c));
    (o.regs[4][0], o)
}

fn s1(op: ScalarOp, a: f32) -> f32 {
    scalar(op, a, 0.0, 0.0).0
}

#[test]
fn every_vector_opcode() {
    let c = [
        [1.5, -2.0, 0.0, 4.0],
        [2.0, -2.0, 3.0, -1.0],
        [10.0, 20.0, 30.0, 40.0],
    ];
    let k = |op: VectorOp| -> [f32; 4] {
        let p = straight(&[vop(op.bits())], 0, Stage::Pixel);
        go(&p, &consts(&c)).regs[0]
    };
    let cases: [(VectorOp, [f32; 4]); 30] = [
        (VectorOp::Add, [3.5, -4.0, 3.0, 3.0]),
        (VectorOp::Mul, [3.0, 4.0, 0.0, -4.0]),
        (VectorOp::Max, [2.0, -2.0, 3.0, 4.0]),
        (VectorOp::Min, [1.5, -2.0, 0.0, -1.0]),
        (VectorOp::Seq, [0.0, 1.0, 0.0, 0.0]),
        (VectorOp::Sgt, [0.0, 0.0, 0.0, 1.0]),
        (VectorOp::Sge, [0.0, 1.0, 0.0, 1.0]),
        (VectorOp::Sne, [1.0, 0.0, 1.0, 1.0]),
        (VectorOp::Frc, [0.5, 0.0, 0.0, 0.0]),
        (VectorOp::Trunc, [1.0, -2.0, 0.0, 4.0]),
        (VectorOp::Floor, [1.0, -2.0, 0.0, 4.0]),
        (VectorOp::Mad, [13.0, 24.0, 30.0, 36.0]),
        (VectorOp::CndEq, [10.0, 20.0, 3.0, 40.0]),
        (VectorOp::CndGe, [2.0, 20.0, 3.0, -1.0]),
        (VectorOp::CndGt, [2.0, 20.0, 30.0, -1.0]),
        (VectorOp::Dp4, [3.0; 4]),
        (VectorOp::Dp3, [7.0; 4]),
        (VectorOp::Dp2Add, [17.0; 4]),
        (VectorOp::Cube, [1.5, 0.0, 8.0, 2.0]),
        (VectorOp::Max4, [4.0; 4]),
        (VectorOp::SetpEqPush, [2.5; 4]),
        (VectorOp::SetpNePush, [2.5; 4]),
        (VectorOp::SetpGtPush, [2.5; 4]),
        (VectorOp::SetpGePush, [2.5; 4]),
        (VectorOp::KillEq, [1.0; 4]),
        (VectorOp::KillGt, [1.0; 4]),
        (VectorOp::KillGe, [1.0; 4]),
        (VectorOp::KillNe, [1.0; 4]),
        (VectorOp::Dst, [1.0, 4.0, 0.0, -1.0]),
        (VectorOp::MaxA, [2.0, -2.0, 3.0, 4.0]),
    ];
    let mut seen = BTreeSet::new();
    for (op, want) in cases {
        assert_eq!(bits4(k(op)), bits4(want), "{}", op.name());
        seen.insert(op.bits());
    }
    assert_eq!(seen.len(), VectorOp::ALL.len());
}

#[test]
fn vector_state_changes() {
    let c = [[0.0, 0.0, 0.0, 0.0], [0.0, 5.0, 0.0, 0.0], [0.0; 4]];
    let p = straight(&[vop(VectorOp::SetpEqPush.bits())], 0, Stage::Pixel);
    let o = go(&p, &consts(&c));
    assert!(o.predicate);
    assert_eq!(o.regs[0], [0.0; 4]);
    let p = straight(&[vop(VectorOp::KillNe.bits())], 0, Stage::Pixel);
    assert!(go(&p, &consts(&c)).killed);
    let p = straight(&[vop(VectorOp::KillGt.bits())], 0, Stage::Pixel);
    assert!(!go(&p, &consts(&c)).killed);
    let c = [[0.0, 0.0, 0.0, 2.5], [0.0; 4], [0.0; 4]];
    let p = straight(&[vop(VectorOp::MaxA.bits())], 0, Stage::Vertex);
    assert_eq!(go(&p, &consts(&c)).a0, 3);
    let c = [[0.0, 0.0, 0.0, -1000.0], [0.0; 4], [0.0; 4]];
    assert_eq!(go(&p, &consts(&c)).a0, -256);
    let c = [[0.0, 0.0, 0.0, 1000.0], [0.0; 4], [0.0; 4]];
    assert_eq!(go(&p, &consts(&c)).a0, 255);
    let c = [[0.0, 0.0, 0.0, f32::NAN], [0.0; 4], [0.0; 4]];
    assert_eq!(go(&p, &consts(&c)).a0, -256);
    let cube = |d: [f32; 3]| {
        let c = [[d[2], d[2], d[0], d[1]], [0.0; 4], [0.0; 4]];
        let p = straight(&[vop(VectorOp::Cube.bits())], 0, Stage::Pixel);
        go(&p, &consts(&c)).regs[0]
    };
    assert_eq!(cube([3.0, 1.0, -2.0]), [-1.0, 2.0, 6.0, 0.0]);
    assert_eq!(cube([-3.0, 1.0, 2.0]), [-1.0, 2.0, -6.0, 1.0]);
    assert_eq!(cube([1.0, 3.0, 2.0]), [2.0, 1.0, 6.0, 2.0]);
    assert_eq!(cube([1.0, -3.0, 2.0]), [-2.0, 1.0, -6.0, 3.0]);
    assert_eq!(cube([1.0, 2.0, -3.0]), [-2.0, -1.0, -6.0, 5.0]);
}

#[test]
fn every_scalar_opcode() {
    let m = f32::MAX;
    let cases: Vec<(ScalarOp, f32, f32, f32, f32)> = vec![
        (ScalarOp::Adds, 1.5, 2.0, 0.0, 3.5),
        (ScalarOp::AddsPrev, 1.5, 0.0, 4.0, 5.5),
        (ScalarOp::Muls, 1.5, 2.0, 0.0, 3.0),
        (ScalarOp::MulsPrev, 1.5, 0.0, 4.0, 6.0),
        (ScalarOp::MulsPrev2, 1.5, 2.0, 4.0, 6.0),
        (ScalarOp::MulsPrev2, 1.5, -2.0, 4.0, -m),
        (ScalarOp::MulsPrev2, 1.5, 2.0, -m, -m),
        (ScalarOp::MulsPrev2, 1.5, f32::INFINITY, 4.0, -m),
        (ScalarOp::Maxs, 1.5, 2.0, 0.0, 2.0),
        (ScalarOp::Mins, 1.5, 2.0, 0.0, 1.5),
        (ScalarOp::Seqs, 0.0, 0.0, 0.0, 1.0),
        (ScalarOp::Sgts, 0.0, 0.0, 0.0, 0.0),
        (ScalarOp::Sges, 0.0, 0.0, 0.0, 1.0),
        (ScalarOp::Snes, 2.0, 0.0, 0.0, 1.0),
        (ScalarOp::Frcs, -1.25, 0.0, 0.0, 0.75),
        (ScalarOp::Truncs, -1.75, 0.0, 0.0, -1.0),
        (ScalarOp::Floors, -1.25, 0.0, 0.0, -2.0),
        (ScalarOp::Exp, 3.0, 0.0, 0.0, 8.0),
        (ScalarOp::Logc, 0.0, 0.0, 0.0, -m),
        (ScalarOp::Log, 8.0, 0.0, 0.0, 3.0),
        (ScalarOp::Rcpc, 0.0, 0.0, 0.0, m),
        (ScalarOp::Rcpf, 0.0, 0.0, 0.0, 0.0),
        (ScalarOp::Rcp, 4.0, 0.0, 0.0, 0.25),
        (ScalarOp::Rsqc, 0.0, 0.0, 0.0, m),
        (ScalarOp::Rsqf, 0.0, 0.0, 0.0, 0.0),
        (ScalarOp::Rsq, 16.0, 0.0, 0.0, 0.25),
        (ScalarOp::MaxAs, 1.5, 2.0, 0.0, 2.0),
        (ScalarOp::MaxAsf, 1.5, 2.0, 0.0, 2.0),
        (ScalarOp::Subs, 1.5, 2.0, 0.0, -0.5),
        (ScalarOp::SubsPrev, 1.5, 0.0, 4.0, -2.5),
        (ScalarOp::SetpEq, 0.0, 0.0, 0.0, 0.0),
        (ScalarOp::SetpNe, 0.0, 0.0, 0.0, 1.0),
        (ScalarOp::SetpGt, 1.0, 0.0, 0.0, 0.0),
        (ScalarOp::SetpGe, -1.0, 0.0, 0.0, 1.0),
        (ScalarOp::SetpInv, 3.0, 0.0, 0.0, 3.0),
        (ScalarOp::SetpInv, 0.0, 0.0, 0.0, 1.0),
        (ScalarOp::SetpInv, 1.0, 0.0, 0.0, 0.0),
        (ScalarOp::SetpPop, 3.0, 0.0, 0.0, 2.0),
        (ScalarOp::SetpPop, 0.5, 0.0, 0.0, 0.0),
        (ScalarOp::SetpClr, 0.0, 0.0, 0.0, m),
        (ScalarOp::SetpRstr, 3.0, 0.0, 0.0, 3.0),
        (ScalarOp::KillsEq, 0.0, 0.0, 0.0, 1.0),
        (ScalarOp::KillsGt, 0.0, 0.0, 0.0, 0.0),
        (ScalarOp::KillsGe, 0.0, 0.0, 0.0, 1.0),
        (ScalarOp::KillsNe, 0.0, 0.0, 0.0, 0.0),
        (ScalarOp::KillsOne, 1.0, 0.0, 0.0, 1.0),
        (ScalarOp::Sqrt, 9.0, 0.0, 0.0, 3.0),
        (ScalarOp::Sin, 0.0, 0.0, 0.0, 0.0),
        (ScalarOp::Cos, 0.0, 0.0, 0.0, 1.0),
        (ScalarOp::RetainPrev, 0.0, 0.0, 4.0, 4.0),
    ];
    let mut seen = BTreeSet::new();
    for &(op, a, b, ps, want) in &cases {
        let (got, o) = scalar(op, a, b, ps);
        assert_eq!(got.to_bits(), want.to_bits(), "{} a={a} b={b}", op.name());
        assert_eq!(o.previous_scalar.to_bits(), want.to_bits(), "{}", op.name());
        seen.insert(op.bits());
    }
    let preds = [
        (ScalarOp::SetpEq, 0.0, true),
        (ScalarOp::SetpNe, 0.0, false),
        (ScalarOp::SetpGt, 1.0, true),
        (ScalarOp::SetpGe, -1.0, false),
        (ScalarOp::SetpInv, 1.0, true),
        (ScalarOp::SetpInv, 0.0, false),
        (ScalarOp::SetpPop, 1.0, true),
        (ScalarOp::SetpPop, 3.0, false),
        (ScalarOp::SetpClr, 0.0, false),
        (ScalarOp::SetpRstr, 0.0, true),
        (ScalarOp::SetpRstr, 2.0, false),
    ];
    for (op, a, p) in preds {
        assert_eq!(
            scalar(op, a, 0.0, 0.0).1.predicate,
            p,
            "{} a={a}",
            op.name()
        );
    }
    for (op, a, k) in [
        (ScalarOp::KillsEq, 0.0, true),
        (ScalarOp::KillsGt, 0.0, false),
        (ScalarOp::KillsGe, 0.0, true),
        (ScalarOp::KillsNe, 0.0, false),
        (ScalarOp::KillsOne, 1.0, true),
        (ScalarOp::KillsOne, 2.0, false),
    ] {
        assert_eq!(scalar(op, a, 0.0, 0.0).1.killed, k, "{}", op.name());
    }
    assert_eq!(scalar(ScalarOp::MaxAs, 2.5, 0.0, 0.0).1.a0, 3);
    assert_eq!(scalar(ScalarOp::MaxAs, -2.5, 0.0, 0.0).1.a0, -2);
    assert_eq!(scalar(ScalarOp::MaxAsf, 2.5, 0.0, 0.0).1.a0, 2);
    assert_eq!(scalar(ScalarOp::MaxAsf, -2.5, 0.0, 0.0).1.a0, -3);
    for (op, n, want) in [
        (ScalarOp::Mulsc0, 42, 12.0),
        (ScalarOp::Mulsc1, 43, 12.0),
        (ScalarOp::Addsc0, 44, 8.0),
        (ScalarOp::Addsc1, 45, 8.0),
        (ScalarOp::Subsc0, 46, 4.0),
        (ScalarOp::Subsc1, 47, 4.0),
    ] {
        assert_eq!(op.bits(), n);
        let w = AluW {
            vmask: 0,
            temp: [1, 1, 1],
            reg: [1, 2, 0],
            swz: [0, 0, 0b0000_0100],
            ..AluW::op(0, n)
        }
        .words();
        let p = straight(&[w], 0, Stage::Vertex);
        let mut inp = consts(&[[0.0, 0.0, 0.0, 6.0]]);
        inp.regs[(n & 1) as usize | 2 | 4] = [2.0, 0.0, 0.0, 0.0];
        assert_eq!(go(&p, &inp).regs[4][0], want, "{}", op.name());
        seen.insert(n);
    }
    assert_eq!(seen.len(), ScalarOp::ALL.len());
}

/// The numeric special cases the module documentation lists, through
/// whole instructions and through the public helpers.
#[test]
fn scalar_special_cases() {
    let (inf, m) = (f32::INFINITY, f32::MAX);
    let nan = f32::NAN;
    let exact = [
        (ScalarOp::Muls, 0.0, inf, 0.0),
        (ScalarOp::Muls, -0.0, inf, 0.0),
        (ScalarOp::Muls, inf, 0.0, 0.0),
        (ScalarOp::Muls, 0.0, nan, 0.0),
        (ScalarOp::Muls, f32::from_bits(1), inf, 0.0),
        (ScalarOp::Muls, inf, 2.0, inf),
        (ScalarOp::Rcp, 0.0, 0.0, inf),
        (ScalarOp::Rcp, -0.0, 0.0, -inf),
        (ScalarOp::Rcp, 1.0, 0.0, 1.0),
        (ScalarOp::Rcp, inf, 0.0, 0.0),
        (ScalarOp::Rcpc, -0.0, 0.0, -m),
        (ScalarOp::Rcpf, -0.0, 0.0, -0.0),
        (ScalarOp::Rcpf, f32::from_bits(1), 0.0, 0.0),
        (ScalarOp::Rsq, 0.0, 0.0, inf),
        (ScalarOp::Rsq, -0.0, 0.0, -inf),
        (ScalarOp::Rsq, 1.0, 0.0, 1.0),
        (ScalarOp::Rsqc, -0.0, 0.0, -m),
        (ScalarOp::Rsqf, -0.0, 0.0, -0.0),
        (ScalarOp::Log, 0.0, 0.0, -inf),
        (ScalarOp::Log, -0.0, 0.0, -inf),
        (ScalarOp::Log, 1.0, 0.0, 0.0),
        (ScalarOp::Log, inf, 0.0, inf),
        (ScalarOp::Logc, -0.0, 0.0, -m),
        (ScalarOp::Logc, 1.0, 0.0, 0.0),
        (ScalarOp::Exp, 0.0, 0.0, 1.0),
        (ScalarOp::Exp, -0.0, 0.0, 1.0),
        (ScalarOp::Exp, -1.0, 0.0, 0.5),
        (ScalarOp::Exp, -inf, 0.0, 0.0),
        (ScalarOp::Exp, inf, 0.0, inf),
        (ScalarOp::Exp, 128.0, 0.0, inf),
        (ScalarOp::Exp, -200.0, 0.0, 0.0),
        (ScalarOp::Maxs, nan, 1.0, 1.0),
        (ScalarOp::Mins, nan, 1.0, 1.0),
        (ScalarOp::Maxs, -0.0, 0.0, -0.0),
        (ScalarOp::Mins, 0.0, -0.0, -0.0),
        (ScalarOp::Sqrt, -0.0, 0.0, -0.0),
    ];
    for (op, a, b, want) in exact {
        let got = scalar(op, a, b, 0.0).0;
        assert_eq!(
            got.to_bits(),
            want.to_bits(),
            "{} a={a} b={b}: {got}",
            op.name()
        );
    }
    for (op, a, b) in [
        (ScalarOp::Maxs, 1.0, nan),
        (ScalarOp::Mins, 1.0, nan),
        (ScalarOp::Rcp, nan, 0.0),
        (ScalarOp::Rsq, -1.0, 0.0),
        (ScalarOp::Log, -1.0, 0.0),
        (ScalarOp::Logc, -1.0, 0.0),
        (ScalarOp::Sqrt, -1.0, 0.0),
        (ScalarOp::Sin, inf, 0.0),
        (ScalarOp::Cos, nan, 0.0),
    ] {
        assert!(
            scalar(op, a, b, 0.0).0.is_nan(),
            "{} a={a} b={b}",
            op.name()
        );
    }
    let pi = std::f32::consts::PI;
    for k in -8..=8 {
        let x = k as f32 * pi / 8.0;
        let (s, c) = (s1(ScalarOp::Sin, x), s1(ScalarOp::Cos, x));
        assert!(
            (s - f64::from(x).sin() as f32).abs() <= 2.0e-7,
            "sin {x}: {s}"
        );
        assert!(
            (c - f64::from(x).cos() as f32).abs() <= 2.0e-7,
            "cos {x}: {c}"
        );
    }
    assert_eq!(s1(ScalarOp::Sin, pi / 2.0), 1.0);
    assert_eq!(s1(ScalarOp::Cos, pi), -1.0);
    assert_eq!(legacy_mul(0.0, inf).to_bits(), 0);
    assert_eq!(legacy_mul(-0.0, -3.0).to_bits(), 0);
    assert!(legacy_mul(nan, 2.0).is_nan());
    assert_eq!(recip(1.0), 1.0);
    assert_eq!(recip_sqrt(4.0), 0.5);
    assert_eq!(log2(1.0).to_bits(), 0);
    assert_eq!(exp2(0.0), 1.0);
    let c = [[0.0, nan, 1.0, 3.0], [nan, 1.0, nan, 2.0], [0.0; 4]];
    let p = straight(&[vop(VectorOp::Max.bits())], 0, Stage::Pixel);
    let r = go(&p, &consts(&c)).regs[0];
    assert!(r[0].is_nan() && r[2].is_nan());
    assert_eq!([r[1], r[3]], [1.0, 3.0]);
    let p = straight(&[vop(VectorOp::Min.bits())], 0, Stage::Pixel);
    let r = go(&p, &consts(&c)).regs[0];
    assert!(r[0].is_nan() && r[2].is_nan());
    assert_eq!([r[1], r[3]], [1.0, 2.0]);
    let c = [[0.0, -0.0, inf, 2.0], [inf, nan, 0.0, 3.0], [-0.0; 4]];
    let p = straight(&[vop(VectorOp::Mad.bits())], 0, Stage::Pixel);
    assert_eq!(
        bits4(go(&p, &consts(&c)).regs[0]),
        bits4([0.0, 0.0, 0.0, 6.0])
    );
    let p = straight(&[vop(VectorOp::Dp4.bits())], 0, Stage::Pixel);
    assert_eq!(go(&p, &consts(&c)).regs[0], [6.0; 4]);
}

#[test]
fn operand_modifiers_and_clamp() {
    let c = [
        [0.0, f32::INFINITY, -0.0, f32::from_bits(1)],
        [f32::INFINITY, 0.0, -0.0, 1.0e30],
        [0.0; 4],
    ];
    let p = straight(&[vop(VectorOp::Mul.bits())], 0, Stage::Pixel);
    assert_eq!(bits4(go(&p, &consts(&c)).regs[0]), [0, 0, 0, 0]);
    let p = straight(&[vop(VectorOp::Add.bits())], 0, Stage::Pixel);
    assert_eq!(go(&p, &consts(&c)).regs[0][3], 1.0e30);
    let w = AluW {
        temp: [0, 1, 0],
        reg: [0, 0x80 | 5, 2],
        neg: [1, 1, 0],
        abs_c: 1,
        swz: [0x77, 0, 0],
        smask: 0,
        ..AluW::op(0, 50)
    }
    .words();
    let p = straight(&[w], 0, Stage::Pixel);
    let mut inp = consts(&[[1.0, -2.0, 3.0, -4.0]]);
    inp.regs[5] = [-10.0, 20.0, -30.0, 40.0];
    assert_eq!(go(&p, &inp).regs[0], [-14.0, -23.0, -32.0, -41.0]);
    let w = AluW {
        temp: [1, 1, 0],
        reg: [1, 2, 0],
        vclamp: 1,
        sclamp: 1,
        ..AluW::op(0, 0)
    }
    .words();
    let p = straight(&[w], 0, Stage::Pixel);
    let mut inp = consts(&[[3.0, 0.0, 0.0, -1.0]]);
    inp.regs[1] = [0.25, 2.0, -1.0, f32::NAN];
    let o = go(&p, &inp);
    assert_eq!(o.regs[0], [0.25, 1.0, 0.0, 0.0]);
    assert_eq!(o.regs[4][0], 1.0);
    assert_eq!(o.previous_scalar, 2.0);
}

#[test]
fn co_issued_operations_read_before_writing() {
    let w = AluW {
        temp: [1, 1, 1],
        reg: [1, 1, 1],
        vdst: 1,
        sdst: 1,
        smask: 0b0010,
        vmask: 0b0001,
        ..AluW::op(VectorOp::Add.bits(), ScalarOp::Adds.bits())
    }
    .words();
    let p = straight(&[w, w], 0, Stage::Vertex);
    let mut inp = Inputs::default();
    inp.regs[1] = [1.0, 10.0, 0.0, 100.0];
    let o = go(&p, &inp);
    assert_eq!(o.regs[1], [4.0, 102.0, 0.0, 100.0]);
}

#[test]
fn empty_export_is_not_a_zero_write() {
    for sdst_rel in [0, 1] {
        let w = AluW {
            export: 1,
            vdst: 0,
            vmask: 0,
            smask: 0,
            sdst_rel,
            ..AluW::op(0, ScalarOp::SetpEq.bits())
        }
        .words();
        let p = straight(&[w], 0, Stage::Pixel);
        let o = go(&p, &Inputs::default());
        assert!(o.predicate);
        let color = o.export(Stage::Pixel, Export::Color(0));
        if sdst_rel == 0 {
            assert_eq!(color, None);
            assert!(o.exports.is_empty());
        } else {
            assert_eq!(color, Some([0.0; 4]));
            assert_eq!(o.exports[&0].1, 0xf);
        }
    }
}

#[test]
fn exports_by_mask() {
    let w = AluW {
        export: 1,
        vdst: 62,
        temp: [0, 0, 0],
        reg: [0, 1, 1],
        vmask: 0b0011,
        smask: 0b0110,
        sdst_rel: 1,
        ..AluW::op(0, 0)
    }
    .words();
    let p = straight(&[w], 0, Stage::Vertex);
    let o = go(&p, &consts(&[[1.0, 2.0, 3.0, 4.0], [5.0, 0.0, 0.0, 7.0]]));
    assert_eq!(o.exports[&62], ([6.0, 1.0, 12.0, 0.0], 0b1111));
    assert_eq!(
        o.export(Stage::Vertex, Export::Position),
        Some([6.0, 1.0, 12.0, 0.0])
    );
    let w = AluW {
        export: 1,
        vdst: 0,
        temp: [0, 0, 0],
        reg: [0, 1, 1],
        vmask: 0b1000,
        smask: 0,
        ..AluW::op(0, 50)
    }
    .words();
    let p = straight(&[w], 0, Stage::Pixel);
    let o = go(&p, &consts(&[[1.0, 2.0, 3.0, 4.0], [5.0, 0.0, 0.0, 7.0]]));
    assert_eq!(o.exports[&0], ([0.0, 0.0, 0.0, 11.0], 0b1000));
    assert_eq!(
        o.export(Stage::Pixel, Export::Color(0)),
        Some([0.0, 0.0, 0.0, 11.0])
    );
    assert_eq!(o.export(Stage::Pixel, Export::Color(1)), None);
    assert_eq!(o.regs[0], [0.0; 4]);
}

/// A vertex buffer of `[f32; 4]` elements at dword `base`, recording each
/// address it serves.
struct Buffer {
    dwords: Vec<f32>,
    base: i64,
    seen: Vec<VertexAddress>,
}

impl Fetcher for Buffer {
    fn vertex(&mut self, f: &VertexFetch, at: VertexAddress) -> [f32; 4] {
        self.seen.push(at);
        let start = self.base + i64::from(at.index) * i64::from(at.stride) + i64::from(f.offset);
        std::array::from_fn(|k| {
            usize::try_from(start + k as i64)
                .ok()
                .and_then(|i| self.dwords.get(i))
                .copied()
                .filter(|_| (k as u32) < f.format.components())
                .unwrap_or(0.0)
        })
    }

    fn texture(&mut self, _: &TextureFetch, _: [f32; 3]) -> Option<[f32; 4]> {
        None
    }
}

/// `R[dst].c = dp4(R1, C[row])`, written to component `c` only.
fn dp4_row(dst: u32, row: u32, c: u32) -> [u32; 3] {
    AluW {
        temp: [1, 0, 1],
        reg: [1, row, 0],
        vdst: dst,
        vmask: 1 << c,
        smask: 0,
        ..AluW::op(VectorOp::Dp4.bits(), 50)
    }
    .words()
}

/// Exports temporary `src` to export register `reg`.
fn export_temp(reg: u32, src: u32) -> [u32; 3] {
    AluW {
        export: 1,
        vdst: reg,
        temp: [1, 1, 1],
        reg: [src, src, src],
        smask: 0,
        ..AluW::op(VectorOp::Max.bits(), 50)
    }
    .words()
}

#[test]
fn vertex_transformed_by_constant_matrix() {
    let fetch = VtxW {
        format: 57,
        stride: 4,
        dst_sel: 1 << 3 | 2 << 6 | 5 << 9,
        cidx: 2,
        csel: 1,
        ..VtxW::default()
    };
    let uv = VtxW {
        format: 37,
        dst: 2,
        mini: 1,
        offset: 3,
        stride: 0,
        dst_sel: 1 << 3 | 4 << 6 | 5 << 9,
        ..VtxW::default()
    };
    let p = prog(
        &[
            exec(1, first_slot(2), 6, 0b0101),
            exec(2, first_slot(2) + 6, 2, 0),
        ],
        &[
            fetch.words(),
            uv.words(),
            dp4_row(3, 0, 0),
            dp4_row(3, 1, 1),
            dp4_row(3, 2, 2),
            dp4_row(3, 3, 3),
            export_temp(62, 3),
            export_temp(0, 2),
        ],
        Stage::Vertex,
    );
    let mvp = [
        [2.0, 0.0, 0.0, 1.0],
        [0.0, 3.0, 0.0, -2.0],
        [0.0, 0.0, 0.5, 0.25],
        [0.0, 0.0, 1.0, 0.0],
    ];
    let mut inp = consts(&mvp);
    inp.regs[0] = [1.75, 0.0, 0.0, 0.0];
    let mut buf = Buffer {
        dwords: vec![
            0.0, 0.0, 0.0, 0.0, 1.0, -1.0, 4.0, 0.125, 0.875, 9.0, 9.0, 9.0,
        ],
        base: 0,
        seen: Vec::new(),
    };
    let o = run(&p, &inp, &mut buf).unwrap();
    assert_eq!(
        buf.seen,
        vec![
            VertexAddress {
                constant: 7,
                stride: 4,
                index: 1,
            };
            2
        ]
    );
    assert_eq!(o.regs[1], [1.0, -1.0, 4.0, 1.0]);
    assert_eq!(
        o.export(Stage::Vertex, Export::Position),
        Some([3.0, -5.0, 2.25, 4.0])
    );
    assert_eq!(
        o.export(Stage::Vertex, Export::Interp(0)),
        Some([0.125, 0.875, 0.0, 1.0])
    );
    assert_eq!(o.instructions, 8);
    let rounded = VtxW { round: 1, ..fetch };
    let p = straight(&[rounded.words()], 1, Stage::Vertex);
    buf.seen.clear();
    run(&p, &inp, &mut buf).unwrap();
    assert_eq!(buf.seen[0].index, 2);
    inp.regs[0][0] = f32::NAN;
    buf.seen.clear();
    run(&p, &inp, &mut buf).unwrap();
    assert_eq!(buf.seen[0].index, 0);
}

/// A texture unit that returns its coordinates and constant index, and
/// records every request.
struct Probe(Vec<(FetchOp, u32, [f32; 3])>);

impl Fetcher for Probe {
    fn vertex(&mut self, _: &VertexFetch, _: VertexAddress) -> [f32; 4] {
        [0.0; 4]
    }

    fn texture(&mut self, t: &TextureFetch, c: [f32; 3]) -> Option<[f32; 4]> {
        self.0.push((t.op, t.constant, c));
        match t.op {
            FetchOp::Texture => Some([c[0], c[1], c[2], t.constant as f32]),
            _ => None,
        }
    }
}

#[test]
fn pixel_shader_with_fake_texture() {
    let t = TexW {
        cidx: 7,
        src_swz: 2 | 1 << 2,
        dst_sel: 3 | 2 << 3 | 1 << 6 | 5 << 9,
        ..TexW::default()
    };
    let lod = TexW {
        op: 24,
        dst: 3,
        ..TexW::default()
    };
    let modulate = AluW {
        export: 1,
        vdst: 0,
        temp: [1, 0, 0],
        reg: [1, 0, 0],
        smask: 0,
        ..AluW::op(VectorOp::Mul.bits(), 50)
    }
    .words();
    let p = straight(&[t.words(), lod.words(), modulate], 0b011, Stage::Pixel);
    let mut inp = consts(&[[0.5, 2.0, 4.0, 0.25]]);
    inp.regs[0] = [0.25, 0.5, 0.75, 1.0];
    inp.regs[3] = [5.0; 4];
    let mut probe = Probe(Vec::new());
    let o = run(&p, &inp, &mut probe).unwrap();
    assert_eq!(o.regs[1], [7.0, 0.25, 0.5, 1.0]);
    assert_eq!(o.regs[3], [5.0; 4]);
    assert_eq!(
        o.export(Stage::Pixel, Export::Color(0)),
        Some([3.5, 0.5, 2.0, 0.25])
    );
    assert_eq!(
        probe.0,
        vec![
            (FetchOp::Texture, 7, [0.75, 0.5, 0.25]),
            (FetchOp::SetTexLod, 0, [0.25, 0.5, 0.75]),
        ]
    );
    let o = go(&p, &inp);
    assert_eq!(o.regs[1], [0.0, 0.0, 0.0, 1.0]);
}

/// `R[dst] = C0 + C0` when the predicate is `value` (predicated ALU).
fn pred_add(dst: u32, value: u32) -> [u32; 3] {
    AluW {
        temp: [0, 0, 0],
        reg: [0, 0, 0],
        vdst: dst,
        predicated: 1,
        pred_value: value,
        smask: 0,
        ..AluW::op(0, 50)
    }
    .words()
}

/// `PRED_SETGTs C0.w`.
fn setp_gt() -> [u32; 3] {
    AluW {
        temp: [0, 0, 0],
        reg: [0, 0, 0],
        vmask: 0,
        smask: 0,
        ..AluW::op(0, ScalarOp::SetpGt.bits())
    }
    .words()
}

#[test]
fn predicated_execs_and_kill() {
    let kill = AluW {
        temp: [0, 0, 0],
        reg: [0, 1, 0],
        vmask: 0,
        smask: 0,
        ..AluW::op(VectorOp::KillGt.bits(), 50)
    }
    .words();
    let s = first_slot(4);
    let p = prog(
        &[
            exec(1, s, 3, 0),
            exec(5, s + 3, 1, 0) | 1 << 42,
            exec(6, s + 4, 1, 0),
            exec(2, 0, 0, 0),
        ],
        &[setp_gt(), pred_add(1, 0), pred_add(2, 1), kill, set(3, 0)],
        Stage::Pixel,
    );
    let o = go(&p, &consts(&[[-1.0, -1.0, -1.0, 2.0]]));
    assert!(o.predicate && o.killed);
    assert_eq!(o.regs[1], [0.0; 4]);
    assert_eq!(o.regs[2], [-2.0, -2.0, -2.0, 4.0]);
    assert_eq!(o.regs[3], [0.0; 4]);
    assert_eq!(o.instructions, 3);
    let o = go(&p, &consts(&[[1.0, 0.0, 0.0, -2.0]]));
    assert!(!o.predicate && !o.killed);
    assert_eq!(o.regs[1], [2.0, 0.0, 0.0, -4.0]);
    assert_eq!(o.regs[2], [0.0; 4]);
    assert_eq!(o.regs[3], [1.0, 0.0, 0.0, -2.0]);
    assert_eq!(o.instructions, 3);
}

#[test]
fn predicated_branch() {
    let setp_eq = AluW {
        temp: [0, 0, 0],
        reg: [0, 0, 0],
        vmask: 0,
        smask: 0,
        ..AluW::op(0, ScalarOp::SetpEq.bits())
    }
    .words();
    let s = first_slot(4);
    let p = prog(
        &[
            exec(1, s, 1, 0),
            branch(11, 3) | 1 << 14 | 1 << 42,
            exec(2, s + 1, 1, 0),
            exec(2, s + 2, 1, 0),
        ],
        &[setp_eq, set(1, 1), set(2, 2)],
        Stage::Vertex,
    );
    let mut c = [[0.0; 4], [1.0; 4], [2.0; 4]];
    let o = go(&p, &consts(&c));
    assert!(o.predicate);
    assert_eq!((o.regs[1], o.regs[2]), ([0.0; 4], [2.0; 4]));
    c[0][3] = 5.0;
    let o = go(&p, &consts(&c));
    assert!(!o.predicate);
    assert_eq!((o.regs[1], o.regs[2]), ([1.0; 4], [0.0; 4]));
    let s = first_slot(5);
    let call = prog(
        &[
            exec(1, s, 1, 0),
            branch(9, 3) | 1 << 14,
            exec(2, s + 1, 1, 0),
            exec(1, s + 2, 1, 0),
            put(0, 44, 4, 10),
        ],
        &[setp_eq, set(1, 1), set(2, 2)],
        Stage::Vertex,
    );
    let o = go(&call, &consts(&c));
    assert_eq!((o.regs[1], o.regs[2]), ([1.0; 4], [2.0; 4]));
    c[0][3] = 0.0;
    let o = go(&call, &consts(&c));
    assert_eq!((o.regs[1], o.regs[2]), ([1.0; 4], [0.0; 4]));
}

/// R1 += C[aL] per iteration, R2.x = R2.w + the previous scalar.
fn loop_body() -> [u32; 3] {
    AluW {
        temp: [1, 0, 1],
        reg: [1, 0, 2],
        vdst: 1,
        c0rel: 1,
        sdst: 2,
        ..AluW::op(0, ScalarOp::AddsPrev.bits())
    }
    .words()
}

#[test]
fn loop_indexes_constants_with_al() {
    let s = first_slot(4);
    let p = prog(
        &[
            looped(7, 3, 1),
            exec(1, s, 1, 0),
            looped(8, 1, 1),
            exec(2, s + 1, 1, 0),
        ],
        &[
            loop_body(),
            AluW {
                temp: [1, 1, 1],
                reg: [1, 1, 1],
                smask: 0,
                vdst: 3,
                ..AluW::op(0, 50)
            }
            .words(),
        ],
        Stage::Vertex,
    );
    let c: Vec<[f32; 4]> = (0..8).map(|i| [i as f32; 4]).collect();
    let mut inp = consts(&c);
    inp.loops[1] = 3 | 2 << 8 | 2 << 16;
    inp.regs[2] = [0.0, 0.0, 0.0, 1.0];
    let o = go(&p, &inp);
    assert_eq!(o.regs[1], [12.0; 4]);
    assert_eq!(o.regs[2][0], 3.0);
    assert_eq!(o.regs[3], [24.0; 4]);
    inp.loops[1] = 0;
    let o = go(&p, &inp);
    assert_eq!(o.regs[1], [0.0; 4]);
    assert_eq!(o.instructions, 1);
    inp.loops[1] = 4 | 6 << 8 | 0xff << 16;
    assert_eq!(go(&p, &inp).regs[1], [18.0; 4]);
    let rel = AluW {
        temp: [1, 1, 1],
        reg: [0x40, 0x40, 0x40],
        vdst: 0x10,
        vdst_rel: 1,
        smask: 0,
        ..AluW::op(0, 50)
    }
    .words();
    let p = prog(
        &[
            looped(7, 3, 0),
            exec(1, s, 1, 0),
            looped(8, 1, 0),
            exec(2, 0, 0, 0),
        ],
        &[rel],
        Stage::Vertex,
    );
    let mut inp = Inputs::default();
    inp.loops[0] = 2 | 62 << 8 | 1 << 16;
    inp.regs[62] = [1.0; 4];
    inp.regs[63] = [3.0; 4];
    let o = go(&p, &inp);
    assert_eq!(o.regs[14], [2.0; 4]);
    assert_eq!(o.regs[15], [6.0; 4]);
}

#[test]
fn loop_predicated_break() {
    let s = first_slot(4);
    let setp = AluW {
        temp: [1, 1, 1],
        reg: [2, 2, 2],
        vmask: 0,
        smask: 0,
        swz: [0, 0, 0b0100_0000],
        ..AluW::op(0, ScalarOp::SetpEq.bits())
    }
    .words();
    let dec = AluW {
        temp: [1, 0, 1],
        reg: [2, 0, 2],
        vdst: 2,
        vmask: 1,
        smask: 0,
        ..AluW::op(0, 50)
    }
    .words();
    let p = prog(
        &[
            looped(7, 3, 0),
            exec(1, s, 2, 0),
            looped(8, 1, 0) | 1 << 21 | 1 << 42,
            exec(2, s + 2, 1, 0),
        ],
        &[dec, setp, vop(0)],
        Stage::Vertex,
    );
    let c = [[-1.0; 4]];
    let mut inp = consts(&c);
    inp.loops[0] = 200;
    inp.regs[2] = [3.0, 0.0, 0.0, 0.0];
    let o = go(&p, &inp);
    assert_eq!(o.regs[2][0], 0.0);
    assert_eq!(o.instructions, 7);
}

#[test]
fn nested_and_repeat_loops() {
    let s = first_slot(9);
    let count = AluW {
        temp: [1, 0, 1],
        reg: [1, 0, 1],
        vdst: 1,
        smask: 0,
        ..AluW::op(0, 50)
    }
    .words();
    let p = prog(
        &[
            looped(7, 5, 0),
            looped(7, 4, 1),
            exec(1, s, 1, 0),
            looped(8, 2, 1),
            looped(8, 1, 0),
            put(looped(7, 8, 2), 13, 1, 1),
            exec(1, s, 1, 0),
            looped(8, 6, 2),
            exec(2, 0, 0, 0),
        ],
        &[count],
        Stage::Vertex,
    );
    let one = [[1.0; 4]];
    let mut inp = consts(&one);
    inp.loops[0] = 3;
    inp.loops[1] = 4;
    inp.loops[2] = 5;
    let o = go(&p, &inp);
    assert_eq!(o.regs[1], [14.0; 4]);
    inp.loops[2] = 2;
    assert_eq!(go(&p, &inp).regs[1], [12.0; 4]);
}

#[test]
fn calls_jumps_and_bool_execs() {
    let s = first_slot(8);
    let p = prog(
        &[
            branch(9, 5) | 1 << 13,
            exec(3, s + 1, 1, 0) | 3 << 34 | 1 << 42,
            exec(3, s + 2, 1, 0) | 3 << 34,
            branch(11, 7) | 36 << 34 | 1 << 42,
            exec(2, s + 3, 1, 0),
            exec(1, s, 1, 0),
            put(0, 44, 4, 10),
            exec(2, s + 4, 1, 0),
        ],
        &[set(1, 1), set(2, 2), set(3, 3), set(4, 4), set(5, 5)],
        Stage::Vertex,
    );
    let c: Vec<[f32; 4]> = (0..6).map(|i| [i as f32; 4]).collect();
    let mut inp = consts(&c);
    inp.bools[0] = 1 << 3;
    inp.bools[1] = 1 << 4;
    let o = go(&p, &inp);
    assert_eq!(o.regs[1], [1.0; 4]);
    assert_eq!(o.regs[2], [2.0; 4]);
    assert_eq!(o.regs[3], [0.0; 4]);
    assert_eq!(o.regs[4], [0.0; 4]);
    assert_eq!(o.regs[5], [5.0; 4]);
    inp.bools = [0; 8];
    let o = go(&p, &inp);
    assert_eq!(o.regs[1], [1.0; 4]);
    assert_eq!(o.regs[2], [0.0; 4]);
    assert_eq!(o.regs[3], [3.0; 4]);
    assert_eq!(o.regs[4], [4.0; 4]);
    assert_eq!(o.regs[5], [0.0; 4]);
}

#[test]
fn a0_relative_constants() {
    let mova = AluW {
        temp: [0, 0, 0],
        reg: [0, 0, 0],
        vmask: 0,
        smask: 0,
        ..AluW::op(0, ScalarOp::MaxAsf.bits())
    }
    .words();
    let read = AluW {
        temp: [0, 0, 0],
        reg: [1, 1, 1],
        c0rel: 1,
        c1rel: 1,
        const_a0: 1,
        smask: 0,
        ..AluW::op(0, 50)
    }
    .words();
    let p = straight(&[mova, read], 0, Stage::Vertex);
    let mut c: Vec<[f32; 4]> = (0..8).map(|i| [i as f32; 4]).collect();
    c[0] = [0.0, 0.0, 0.0, 3.75];
    let o = go(&p, &consts(&c));
    assert_eq!(o.a0, 3);
    assert_eq!(o.regs[0], [8.0; 4]);
    c[0][3] = -9.0;
    let o = go(&p, &consts(&c));
    assert_eq!(o.a0, -9);
    assert_eq!(o.regs[0], [0.0; 4]);
}

#[test]
fn stops() {
    let alu = vop(0);
    let p = prog(
        &[branch(11, 0) | 1 << 13, exec(2, 1, 1, 0)],
        &[alu],
        Stage::Vertex,
    );
    let inp = Inputs {
        step_limit: 1000,
        ..Inputs::default()
    };
    assert_eq!(run(&p, &inp, &mut NoFetch), Err(Stop::StepLimit));
    let p = prog(&[exec(1, 1, 1, 0)], &[alu], Stage::Vertex);
    assert_eq!(
        run(&p, &Inputs::default(), &mut NoFetch),
        Err(Stop::RanPastCf(2))
    );
    let p = prog(&[looped(8, 0, 0), exec(2, 1, 1, 0)], &[alu], Stage::Vertex);
    assert_eq!(
        run(&p, &Inputs::default(), &mut NoFetch),
        Err(Stop::LoopUnderflow)
    );
    let p = prog(
        &[branch(9, 0) | 1 << 13, exec(2, 1, 1, 0)],
        &[alu],
        Stage::Vertex,
    );
    assert_eq!(
        run(&p, &Inputs::default(), &mut NoFetch),
        Err(Stop::CallDepth)
    );
    let s = first_slot(6);
    let p = prog(
        &[
            looped(7, 5, 0),
            looped(7, 5, 0),
            looped(7, 5, 0),
            looped(7, 5, 0),
            looped(7, 5, 0),
            exec(2, s, 1, 0),
        ],
        &[alu],
        Stage::Vertex,
    );
    let mut inp = Inputs::default();
    inp.loops[0] = 1;
    assert_eq!(run(&p, &inp, &mut NoFetch), Err(Stop::LoopDepth));
    let mini = VtxW {
        mini: 1,
        ..VtxW::default()
    };
    let p = straight(&[mini.words()], 1, Stage::Vertex);
    assert_eq!(
        run(&p, &Inputs::default(), &mut NoFetch),
        Err(Stop::MiniFetchFirst)
    );
    let s = first_slot(3);
    let p = prog(
        &[
            exec(4, s, 1, 0) | 1 << 34 | 1 << 42,
            put(0, 44, 4, 10),
            exec(2, s, 1, 0),
        ],
        &[alu],
        Stage::Vertex,
    );
    assert_eq!(go(&p, &Inputs::default()).instructions, 1);
    assert_eq!(Stop::StepLimit.to_string(), "step limit reached");
}
