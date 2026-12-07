//! Known answers: hand-encoded programs translated in KAT form and run on
//! the SPIR-V interpreter. Each expected value is the result the cited page
//! of AMD's R700-Family ISA document defines.

mod common;

use common::*;
use relift_gpu_r700::translate::{KAT_KILLED, KAT_OUT, KAT_POSITION, Stage};

/// Runs one ALU clause with C0 = `c0` and C1 = `c1`, then exports R1 to
/// PARAM0 and R2 to PARAM1; returns (R1, R2).
fn alu(groups: Vec<(Vec<A>, Vec<u32>)>, c0: [u32; 4], c1: [u32; 4]) -> ([u32; 4], [u32; 4]) {
    let w = assemble(&[
        Cf::Alu(groups),
        Cf::Exp {
            ty: 2,
            base: 0,
            gpr: 1,
            swizzle: XYZW,
            burst: 1,
        },
    ]);
    let inp = Inputs {
        cfile: vec![(0, c0), (1, c1)],
        ..Inputs::default()
    };
    let out = run(&w, &kat_options(Stage::Vertex), &inp);
    (out[KAT_OUT as usize], out[KAT_OUT as usize + 1])
}

fn one(a: A, c0: [u32; 4]) -> u32 {
    alu(vec![(vec![a], vec![])], c0, [0; 4]).0[a.elem as usize]
}

const C0X: S = S {
    sel: C0,
    chan: 0,
    neg: false,
    abs: false,
};
const C0Y: S = S {
    sel: C0,
    chan: 1,
    neg: false,
    abs: false,
};
const C0Z: S = S {
    sel: C0,
    chan: 2,
    neg: false,
    abs: false,
};

/// §9.2 MUL: "Zero times anything equals zero"; MUL_IEEE uses IEEE rules.
#[test]
fn mul_zero_rule() {
    assert_eq!(one(op2(1, 1, 0, C0X, C0Y), [0, INF, 0, 0]), 0);
    assert_eq!(one(op2(1, 1, 0, C0X, C0Y), [0x8000_0000, NAN, 0, 0]), 0);
    let ieee = one(op2(2, 1, 0, C0X, C0Y), [0, INF, 0, 0]);
    assert!(f32::from_bits(ieee).is_nan(), "{ieee:#x}");
    assert_eq!(
        one(op2(1, 1, 0, C0X, C0Y), [TWO, 0x4040_0000, 0, 0]),
        0x40c0_0000
    );
}

/// §9.2 MULADD (zero rule) and MULADD_IEEE; MULADD_D2 halves (§4.9.1).
#[test]
fn muladd() {
    assert_eq!(one(op3(16, 1, 0, C0X, C0Y, C0Z), [0, NAN, ONE, 0]), ONE);
    let ieee = one(op3(20, 1, 0, C0X, C0Y, C0Z), [0, NAN, ONE, 0]);
    assert!(f32::from_bits(ieee).is_nan());
    // (2 * 3 + 1) / 2 = 3.5
    assert_eq!(
        one(op3(19, 1, 0, C0X, C0Y, C0Z), [TWO, 0x4040_0000, ONE, 0]),
        0x4060_0000
    );
    // Two roundings, not one: 1+2^-23 squared minus 1 loses the 2^-46
    // term a fused operation would keep.
    let e = 0x3f80_0001;
    let neg1 = 0xbf80_0000;
    let r = one(op3(20, 1, 0, C0X, C0Y, C0Z), [e, e, neg1, 0]);
    assert_eq!(r, 0x3480_0000, "{r:#x} = 2^-22");
}

/// §9.2 MAX: src0 >= src1 ? src0 : src1, so NaN picks by position;
/// MAX_DX10 returns the number.
#[test]
fn max_nan() {
    assert_eq!(one(op2(3, 1, 0, C0X, C0Y), [NAN, ONE, 0, 0]), ONE);
    assert_eq!(one(op2(3, 1, 0, C0X, C0Y), [ONE, NAN, 0, 0]), NAN);
    assert_eq!(one(op2(5, 1, 0, C0X, C0Y), [ONE, NAN, 0, 0]), ONE);
    assert_eq!(one(op2(4, 1, 0, C0X, C0Y), [TWO, ONE, 0, 0]), ONE);
}

/// §9.2 SET*: 1.0/0.0; the DX10 forms give 0xFFFFFFFF/0; SETNE is true
/// for NaN.
#[test]
fn set() {
    assert_eq!(one(op2(11, 1, 0, C0X, C0Y), [NAN, NAN, 0, 0]), ONE);
    assert_eq!(one(op2(8, 1, 0, C0X, C0Y), [NAN, NAN, 0, 0]), 0);
    assert_eq!(one(op2(10, 1, 0, C0X, C0Y), [ONE, ONE, 0, 0]), ONE);
    assert_eq!(one(op2(12, 1, 0, C0X, C0Y), [ONE, ONE, 0, 0]), u32::MAX);
    assert_eq!(one(op2(62, 1, 0, C0X, C0Y), [u32::MAX, 1, 0, 0]), u32::MAX);
    assert_eq!(one(op2(59, 1, 0, C0X, C0Y), [u32::MAX, 1, 0, 0]), 0);
}

/// §9.2 RECIPSQRT_*: RECIPSQRT_IEEE(+0) = +inf, the FF form clamps it to
/// +0 and the CLAMPED form to MAX_FLOAT (the RECIP_* forms share the
/// clamp code; the interpreter has no OpFDiv, so they are only validated);
/// LOG_CLAMPED(0) = -MAX_FLOAT; EXP_IEEE(-0) = 1.
#[test]
fn trans_clamps() {
    let t = |inst, x: u32| one(op2(inst, 1, 0, C0X, S::default()), [x, 0, 0, 0]);
    assert_eq!(t(105, 0), INF);
    assert_eq!(t(104, 0), 0);
    assert_eq!(t(103, 0), MAX);
    assert_eq!(t(105, 0x4080_0000), HALF);
    assert_eq!(t(105, ONE), ONE);
    assert_eq!(t(98, 0), 0x8000_0000 | MAX);
    assert_eq!(t(99, 0), NINF);
    assert_eq!(t(99, ONE), 0);
    assert_eq!(t(97, 0x8000_0000), ONE);
    assert_eq!(t(106, 0x4080_0000), TWO);
    for inst in [100, 101, 102] {
        let w = assemble(&[
            Cf::Alu(vec![(vec![op2(inst, 1, 0, C0X, S::default())], vec![])]),
            Cf::Exp {
                ty: 2,
                base: 0,
                gpr: 1,
                swizzle: XYZW,
                burst: 0,
            },
        ]);
        let p = relift_gpu_r700::decode(&w).unwrap();
        spirv_val(&relift_gpu_r700::translate(&p, &kat_options(Stage::Vertex)).unwrap());
    }
}

/// FLT_TO_INT truncates (§9.2); relift saturates and maps NaN to 0.
#[test]
fn flt_to_int() {
    let f = |x: f32| one(op2(107, 1, 0, C0X, S::default()), [x.to_bits(), 0, 0, 0]);
    assert_eq!(f(-3.7), (-3i32) as u32);
    assert_eq!(f(3e9), 0x7fff_ffff);
    assert_eq!(f(-3e9), 0x8000_0000);
    assert_eq!(f(f32::NAN), 0);
    let u = |x: f32| one(op2(121, 1, 0, C0X, S::default()), [x.to_bits(), 0, 0, 0]);
    assert_eq!(u(3e9), 3_000_000_000);
    assert_eq!(u(-1.0), 0);
    assert_eq!(u(5e9), u32::MAX);
    let i2f = one(op2(108, 1, 0, C0X, S::default()), [(-2i32) as u32, 0, 0, 0]);
    assert_eq!(i2f, (-2.0f32).to_bits());
}

#[test]
fn integer() {
    assert_eq!(one(op2(53, 1, 0, C0X, C0Y), [5, 7, 0, 0]), (-2i32) as u32);
    // Shift counts use the low five bits.
    assert_eq!(one(op2(114, 1, 0, C0X, C0Y), [3, 33, 0, 0]), 6);
    assert_eq!(
        one(op2(112, 1, 0, C0X, C0Y), [0x8000_0000, 4, 0, 0]),
        0xf800_0000
    );
    assert_eq!(one(op2(54, 1, 0, C0X, C0Y), [u32::MAX, 1, 0, 0]), 1);
    assert_eq!(one(op2(56, 1, 0, C0X, C0Y), [u32::MAX, 1, 0, 0]), u32::MAX);
    assert_eq!(
        one(op2(118, 1, 0, C0X, C0Y), [u32::MAX, u32::MAX, 0, 0]),
        0xffff_fffe
    );
}

/// §4.3: a group reads all its sources before it writes, so two MOVs swap.
#[test]
fn group_reads_before_writes() {
    let (r1, _) = alu(
        vec![
            (
                vec![
                    op2(25, 1, 0, C0X, S::default()),
                    op2(25, 1, 1, C0Y, S::default()),
                ],
                vec![],
            ),
            (
                vec![
                    op2(25, 1, 0, r(1, 1), S::default()),
                    op2(25, 1, 1, r(1, 0), S::default()),
                ],
                vec![],
            ),
        ],
        [ONE, TWO, 0, 0],
        [0; 4],
    );
    assert_eq!(&r1[..2], &[TWO, ONE]);
}

/// §4.6.2 PV and PS, a two-slot literal (§4.7.6), and ALU.Trans winning a
/// shared GPR element (§4.9.2).
#[test]
fn pv_ps_literals_trans() {
    let lit = |chan| k(LIT, chan);
    let (r1, r2) = alu(
        vec![
            (
                vec![
                    op2(0, 1, 0, C0X, C0Y).nowrite(),
                    // A second write to element x goes to ALU.Trans.
                    op2(25, 2, 0, lit(2), S::default()),
                ],
                vec![0, 0, 0x4040_0000, 0],
            ),
            (
                vec![
                    op2(1, 1, 0, k(PV, 0), k(PS, 3)),
                    op2(25, 2, 1, lit(0), S::default()),
                    op2(25, 2, 1, lit(1), S::default()),
                ],
                vec![0x4100_0000, 0x4110_0000],
            ),
        ],
        [ONE, TWO, 0, 0],
        [0; 4],
    );
    // PV0.x = 3, PS0 = 3 (the literal's z): R1.x = 9.
    assert_eq!(r1[0], 0x4110_0000);
    assert_eq!(r2[0], 0x4040_0000);
    // The trans unit's R2.y (9.0) wins over the vector unit's (8.0).
    assert_eq!(r2[1], 0x4110_0000);
}

/// §4.9.1: OMOD then CLAMP; clamp maps NaN to 0.
#[test]
fn omod_clamp() {
    let a = op2(0, 1, 0, C0X, C0Y).omod(1).clamp();
    assert_eq!(one(a, [0.3f32.to_bits(), 0.4f32.to_bits(), 0, 0]), ONE);
    let a = op2(0, 1, 0, C0X, C0Y).omod(3);
    assert_eq!(one(a, [ONE, ONE, 0, 0]), ONE);
    let a = op2(2, 1, 0, C0X, C0Y).clamp();
    assert_eq!(one(a, [0, INF, 0, 0]), 0);
    // Abs before negate (§4.7.2).
    let s = S {
        neg: true,
        abs: true,
        ..C0X
    };
    assert_eq!(
        one(op2(25, 1, 0, s, S::default()), [ONE, 0, 0, 0]),
        0xbf80_0000
    );
}

/// §9.2 DOT4 (zero rule, all four vector slots) against DOT4_IEEE.
#[test]
fn dot4() {
    let g = |inst| {
        (0..4)
            .map(|e| op2(inst, 1, e, r(3, e), k(C0 + 1, e)))
            .collect::<Vec<_>>()
    };
    let load = (
        (0..4)
            .map(|e| op2(25, 3, e, k(C0, e), S::default()))
            .collect::<Vec<_>>(),
        vec![],
    );
    let (r1, _) = alu(
        vec![load.clone(), (g(80), vec![])],
        [0, ONE, TWO, 0x4040_0000],
        [INF, ONE, ONE, ONE],
    );
    assert_eq!(r1, [0x40c0_0000; 4]);
    let (r1, _) = alu(
        vec![load, (g(81), vec![])],
        [0, ONE, TWO, 0x4040_0000],
        [INF, ONE, ONE, ONE],
    );
    assert!(f32::from_bits(r1[0]).is_nan());
}

/// §9.2 CNDGE and CNDE_INT.
#[test]
fn cnd() {
    let a = op3(26, 1, 0, C0X, C0Y, C0Z);
    assert_eq!(one(a, [0x8000_0000, ONE, TWO, 0]), ONE);
    assert_eq!(one(a, [0xbf80_0000, ONE, TWO, 0]), TWO);
    let a = op3(28, 1, 0, C0X, C0Y, C0Z);
    assert_eq!(one(a, [0, 5, 6, 0]), 5);
}

/// §4.9.2: a write past the declared GPRs (and below the clause
/// temporaries) is dropped.
#[test]
fn out_of_range_write() {
    let w = assemble(&[
        Cf::Alu(vec![(vec![op2(25, 9, 0, C0X, S::default())], vec![])]),
        Cf::Exp {
            ty: 2,
            base: 0,
            gpr: 9,
            swizzle: XYZW,
            burst: 0,
        },
    ]);
    let inp = Inputs {
        cfile: vec![(0, [ONE; 4])],
        ..Inputs::default()
    };
    let mut o = kat_options(Stage::Vertex);
    o.num_gprs = 4;
    assert_eq!(run(&w, &o, &inp)[KAT_OUT as usize][0], 0);
    o.num_gprs = 10;
    assert_eq!(run(&w, &o, &inp)[KAT_OUT as usize][0], ONE);
}

/// §9.2 KILLGT in a pixel program, and export selects 0/1/mask (§10.1).
#[test]
fn kill_and_export_selects() {
    let prog = |x: u32| {
        let w = assemble(&[
            Cf::Alu(vec![(vec![op2(45, 1, 0, C0X, C0Y)], vec![])]),
            Cf::Exp {
                ty: 0,
                base: 0,
                gpr: 0,
                // x, 0, 1, masked
                swizzle: 4 << 3 | 5 << 6 | 7 << 9,
                burst: 0,
            },
        ]);
        let inp = Inputs {
            cfile: vec![(0, [x, ONE, 0, 0])],
            io: vec![(0, [TWO, TWO, TWO, TWO])],
            ..Inputs::default()
        };
        let mut o = kat_options(Stage::Pixel);
        o.ps_inputs = vec![relift_gpu_r700::translate::PsInput::of(0)];
        run(&w, &o, &inp)
    };
    let killed = prog(TWO);
    assert_eq!(killed[KAT_KILLED as usize][0], 1);
    assert_eq!(killed[KAT_OUT as usize], [0; 4]);
    let kept = prog(ONE);
    assert_eq!(kept[KAT_KILLED as usize][0], 0);
    assert_eq!(kept[KAT_OUT as usize], [TWO, 0, ONE, 0]);
}

/// kcache constants (UniformBlock mode, §4.6.4 and CF_ALU_WORD0/1).
#[test]
fn kcache() {
    let mut w = assemble(&[
        Cf::Alu(vec![(
            vec![op2(25, 1, 0, k(KC0 + 17, 2), S::default())],
            vec![],
        )]),
        Cf::Exp {
            ty: 2,
            base: 0,
            gpr: 1,
            swizzle: XYZW,
            burst: 0,
        },
    ]);
    // Lock lines 1 and 2 of bank 0 (KCACHE_MODE0 = LOCK_2, ADDR0 = 1).
    w[0] |= 2 << 30;
    w[1] |= 1 << 2;
    let inp = Inputs {
        kc0: vec![(33, [0, 0, 0x1234_5678, 0])],
        ..Inputs::default()
    };
    let out = run(&w, &kat_options(Stage::Vertex), &inp);
    assert_eq!(out[KAT_OUT as usize][0], 0x1234_5678);
}

/// The vertex input convention: R0.x is the vertex index, R0.w the
/// instance index; CALL_FS loads GPR k+1 from semantic SQ_VTX_SEMANTIC[k].
#[test]
fn vertex_inputs() {
    let w = assemble(&[
        Cf::Plain(19),
        Cf::Exp {
            ty: 1,
            base: 60,
            gpr: 2,
            swizzle: XYZW,
            burst: 0,
        },
        Cf::Exp {
            ty: 2,
            base: 0,
            gpr: 0,
            swizzle: XYZW,
            burst: 1,
        },
    ]);
    let mut o = kat_options(Stage::Vertex);
    o.vtx_semantics = vec![3, 5];
    let inp = Inputs {
        io: vec![
            (3, [1, 2, 3, 4]),
            (5, [5, 6, 7, 8]),
            (62, [7, 0, 0, 0]),
            (63, [9, 0, 0, 0]),
        ],
        ..Inputs::default()
    };
    let out = run(&w, &o, &inp);
    assert_eq!(out[KAT_POSITION as usize], [5, 6, 7, 8]);
    assert_eq!(out[KAT_OUT as usize], [7, 0, 0, 9]);
    assert_eq!(out[KAT_OUT as usize + 1], [1, 2, 3, 4]);
}
