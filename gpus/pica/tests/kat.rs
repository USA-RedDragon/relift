//! Known-answer tests: each program runs in the KAT form on the SPIR-V
//! interpreter; results are checked against 3dbrew's hardware table where
//! it gives one and against `relift_gpu_pica::f24`'s reference otherwise.

mod common;

use common::*;
use relift_gpu_pica::f24;

/// The largest f24 subnormal (3dbrew's `s`).
fn sub() -> u32 {
    f24::to_f32(0x00_ffff)
}

/// The smallest f24 normal, 2^-62 (3dbrew's `n`).
const N: u32 = 65 << 23;

fn cv(n: u32, x: [u32; 4]) -> Inputs {
    Inputs {
        c: vec![(n, x)],
        ..Inputs::default()
    }
}

fn two(c0: [u32; 4], c1: [u32; 4]) -> Inputs {
    Inputs {
        c: vec![(0, c0), (1, c1)],
        ..Inputs::default()
    }
}

/// `op r0, c0, r1` after `mov r1, c1`.
fn binary(op: u32, a: [u32; 4], b: [u32; 4]) -> [u32; 4] {
    let mut p = Asm::default();
    p.f1u(MOV, rd(1), "xyzw", c(1))
        .f1(op, rd(0), "xyzw", c(0), r(1))
        .plain(END);
    run(&p, &two(a, b)).r[0]
}

fn unary(op: u32, a: u32) -> u32 {
    let mut p = Asm::default();
    p.f1u(op, rd(0), "xyzw", c(0)).plain(END);
    let out = run(&p, &cv(0, [a, 0, 0, 0])).r[0];
    assert!(out.iter().all(|&x| x == out[0]), "{op:#x}: {out:x?}");
    out[0]
}

#[test]
fn mul_zero_times_inf_is_zero() {
    let r = binary(MUL, [0, INF, NINF, NAN], [INF, 0, 0, 0]);
    assert_eq!(r, [0, 0, 0, NAN]);
}

#[test]
fn mul_flushes_subnormals() {
    let r = binary(MUL, [sub(), N, TWO, ONE], [TWO, HALF, N, sub()]);
    assert_eq!(r, [0, 0, fb(2.0 * 2f32.powi(-62)), 0]);
}

#[test]
fn add_inf_minus_inf_is_nan() {
    let r = binary(ADD, [INF, INF, ONE, fb(-1.0)], [NINF, INF, fb(-1.0), ONE]);
    assert_eq!(r, [NAN, INF, 0, 0]);
}

#[test]
fn dot_products_use_the_zero_rule() {
    let a = [INF, ONE, TWO, fb(3.0)];
    let b = [0, ONE, ONE, ONE];
    assert_eq!(binary(DP3, a, b), [fb(3.0); 4]);
    assert_eq!(binary(DP4, a, b), [fb(6.0); 4]);
    assert_eq!(binary(DPH, a, b), [fb(4.0); 4]);
}

#[test]
fn mad_zero_times_inf_then_add() {
    let mut p = Asm::default();
    p.f1u(MOV, rd(1), "xyzw", c(1))
        .f1u(MOV, rd(2), "xyzw", c(2))
        .mad(rd(0), "xyzw", r(1), c(0), r(2))
        .plain(END);
    let inp = Inputs {
        c: vec![
            (0, [0, INF, TWO, NAN]),
            (1, [INF, 0, fb(3.0), 0]),
            (2, [ONE, ONE, ONE, ONE]),
        ],
        ..Inputs::default()
    };
    assert_eq!(run(&p, &inp).r[0], [ONE, ONE, fb(7.0), NAN]);
}

#[test]
fn madi_takes_the_wide_third_source() {
    let mut p = Asm::default();
    p.f1u(MOV, rd(1), "xyzw", c(1))
        .f1u(MOV, rd(2), "xyzw", c(2))
        .madi(rd(0), "xyzw", r(1), r(2).sw("wzyx"), c(0).neg())
        .plain(END);
    let inp = Inputs {
        c: vec![
            (0, [ONE, TWO, 0, NINF]),
            (1, [TWO, TWO, TWO, 0]),
            (2, [ONE, TWO, fb(3.0), fb(4.0)]),
        ],
        ..Inputs::default()
    };
    assert_eq!(run(&p, &inp).r[0], [fb(7.0), fb(4.0), fb(4.0), INF]);
}

#[test]
fn rcp_table() {
    for (x, want) in [
        (0, INF),
        (INF, 0),
        (NINF, 0),
        (NAN, NAN),
        (TWO, HALF),
        (fb(-4.0), fb(-0.25)),
    ] {
        assert_eq!(unary(RCP, x), want, "rcp({x:#x})");
    }
}

#[test]
fn rcp_of_negated_zero_is_inf() {
    let mut p = Asm::default();
    p.f1u(RCP, rd(0), "xyzw", c(0).neg()).plain(END);
    assert_eq!(run(&p, &cv(0, [0; 4])).r[0], [INF; 4]);
}

#[test]
fn rsq_table() {
    for (x, want) in [
        (0, INF),
        (fb(-2.0), NAN),
        (INF, 0),
        (NINF, NAN),
        (NAN, NAN),
        (fb(4.0), HALF),
    ] {
        assert_eq!(unary(RSQ, x), want, "rsq({x:#x})");
    }
}

#[test]
fn rsq_of_rcp_of_minus_inf() {
    let mut p = Asm::default();
    p.f1u(RCP, rd(1), "xyzw", c(0))
        .f1u(RSQ, rd(0), "xyzw", r(1))
        .plain(END);
    let out = run(&p, &cv(0, [NINF; 4]));
    assert_eq!(out.r[1], [0; 4]);
    assert_eq!(out.r[0], [INF; 4]);
}

#[test]
fn max_min_table() {
    let a = [0, 0, 0, NAN];
    let b = [INF, NINF, NAN, 0];
    assert_eq!(binary(MAX, a, b), [INF, 0, NAN, 0]);
    assert_eq!(binary(MIN, a, b), [0, NINF, NAN, 0]);
    assert_eq!(
        binary(MAX, [NINF, sub(), 0, 0], [INF, 0, 0, 0]),
        [INF, sub(), 0, 0]
    );
    assert_eq!(
        binary(MIN, [NINF, 0, 0, 0], [INF, 0, 0, 0]),
        [NINF, 0, 0, 0]
    );
}

#[test]
fn cmp_does_not_flush() {
    let mut p = Asm::default();
    p.f1u(MOV, rd(1), "xyzw", c(1))
        .cmp(c(0), 0, 4, r(1))
        .plain(END);
    let out = run(&p, &two([sub(), sub(), 0, 0], [0; 4]));
    assert_eq!(out.cmp, (false, true));
}

#[test]
fn cmp_operators() {
    let names = ["eq", "ne", "lt", "le", "gt", "ge", "lg", "or"];
    let pairs: [(u32, u32); 4] = [(ONE, TWO), (TWO, ONE), (ONE, ONE), (NAN, ONE)];
    for (k, name) in names.iter().enumerate() {
        let k = k as u32;
        let mut p = Asm::default();
        p.f1u(MOV, rd(1), "xyzw", c(1))
            .cmp(c(0), k, k, r(1))
            .plain(END);
        let inps: Vec<Inputs> = pairs
            .iter()
            .map(|&(a, b)| two([a, a, 0, 0], [b, b, 0, 0]))
            .collect();
        let outs = run_batch(&p, &inps);
        for (&(a, b), out) in pairs.iter().zip(&outs) {
            let (fa, fbv) = (f32::from_bits(a), f32::from_bits(b));
            let want = match *name {
                "eq" => fa == fbv,
                "ne" => fa != fbv,
                "lt" => fa < fbv,
                "le" => fa <= fbv,
                "gt" => fa > fbv,
                "ge" => fa >= fbv,
                "lg" => fa != fbv && !fa.is_nan() && !fbv.is_nan(),
                _ => !fa.is_nan() && !fbv.is_nan(),
            };
            assert_eq!(out.cmp, (want, want), "{name} {fa} {fbv}");
        }
    }
}

#[test]
fn half_63_times_is_zero() {
    for (n, zero) in [(61, false), (62, true)] {
        let mut p = Asm::default();
        p.f1u(MOV, rd(0), "xyzw", c(1))
            .f3(LOOP, 0, 2, 0)
            .f1(MUL, rd(0), "xyzw", c(0), r(0))
            .plain(END);
        let inp = Inputs {
            c: vec![(0, [HALF; 4]), (1, [ONE; 4])],
            i: vec![(0, [n, 0, 1, 0])],
            ..Inputs::default()
        };
        let out = run(&p, &inp);
        assert_eq!(out.ended, 1);
        assert_eq!(
            out.r[0][0] == 0,
            zero,
            "{} halvings: {:#x}",
            n + 1,
            out.r[0][0]
        );
        if !zero {
            assert_eq!(out.r[0][0], N);
        }
        assert_eq!(out.al, n + 1);
    }
}

#[test]
fn swizzle_negate_and_mask() {
    let mut p = Asm::default();
    p.f1u(MOV, rd(0), "xyzw", c(1))
        .f1u(MOV, rd(0), "xz", c(0).sw("wzyx").neg())
        .f1u(MOV, rd(1), "yw", c(0).sw("y"))
        .f1(
            ADD,
            rd(2),
            "xyzw",
            c(0).sw("xxyy").neg(),
            r(0).sw("wzyx").neg(),
        )
        .plain(END);
    let one234 = [ONE, TWO, fb(3.0), fb(4.0)];
    let out = run(&p, &two(one234, [fb(9.0); 4]));
    assert_eq!(out.r[0], [fb(-4.0), fb(9.0), fb(-2.0), fb(9.0)]);
    assert_eq!(out.r[1], [0, TWO, 0, TWO]);
    assert_eq!(out.r[2], [fb(-10.0), ONE, fb(-11.0), fb(2.0)]);
}

#[test]
fn negated_zero_stays_positive() {
    let mut p = Asm::default();
    p.f1u(MOV, rd(0), "xyzw", c(0).neg()).plain(END);
    assert_eq!(run(&p, &cv(0, [0; 4])).r[0], [0; 4]);
}

fn numbered() -> Inputs {
    let mut inp = Inputs::default();
    for k in 1..96 {
        inp.c.push((k, [fb(k as f32); 4]));
    }
    inp
}

#[test]
fn relative_addressing() {
    let mut p = Asm::default();
    p.mova("xy", c(0))
        .f1u(MOV, rd(0), "xyzw", c(4).idx(1))
        .f1u(MOV, rd(1), "xyzw", c(4).idx(2))
        .f1u(MOV, rd(2), "xyzw", c(90).idx(1))
        .plain(END);
    let mut inp = numbered();
    inp.c.push((0, [fb(2.9), fb(-1.5), 0, 0]));
    let out = run(&p, &inp);
    assert_eq!(out.a0, (2, -1));
    assert_eq!(out.r[0], [fb(6.0); 4]);
    assert_eq!(out.r[1], [fb(3.0); 4]);
    assert_eq!(out.r[2], [fb(92.0); 4]);
}

#[test]
fn relative_out_of_range() {
    let mut p = Asm::default();
    p.mova("xy", c(0))
        .f1u(MOV, rd(0), "xyzw", c(90).idx(1))
        .f1u(MOV, rd(1), "xyzw", c(5).idx(2))
        .f1u(MOV, rd(2), "xyzw", c(10).idx(1))
        .plain(END);
    let mut inp = numbered();
    inp.c.push((0, [fb(10.0), fb(200.0), 0, 0]));
    let out = run(&p, &inp);
    assert_eq!(out.r[0], [ONE; 4]);
    assert_eq!(out.r[1], [fb(5.0); 4]);
    assert_eq!(out.r[2], [fb(20.0); 4]);
}

#[test]
fn relative_wraps_at_128() {
    let mut p = Asm::default();
    p.mova("x", c(0))
        .f1u(MOV, rd(0), "xyzw", c(90).idx(1))
        .plain(END);
    let mut inp = numbered();
    inp.c.push((0, [fb(100.0), 0, 0, 0]));
    assert_eq!(run(&p, &inp).r[0], [fb(62.0); 4]);
}

#[test]
fn relative_by_al_in_a_loop() {
    let mut p = Asm::default();
    p.f1u(MOV, rd(0), "xyzw", c(0))
        .f3(LOOP, 1, 2, 0)
        .f1(ADD, rd(0), "xyzw", c(10).idx(3), r(0))
        .plain(END);
    let mut inp = numbered();
    inp.c.push((0, [0; 4]));
    inp.i.push((1, [3, 2, 3, 0]));
    let out = run(&p, &inp);
    assert_eq!(out.r[0], [fb(12.0 + 15.0 + 18.0 + 21.0); 4]);
    assert_eq!(out.al, 14);
}

#[test]
fn mova_truncates() {
    let mut p = Asm::default();
    p.mova("x", c(0)).mova("y", c(0).sw("y")).plain(END);
    let out = run(&p, &cv(0, [fb(-1.9), fb(127.99), 0, 0]));
    assert_eq!(out.a0, (-1, 127));
}

#[test]
fn inverted_forms() {
    let mut p = Asm::default();
    p.f1u(MOV, rd(1), "xyzw", c(1))
        .f1i(SGEI, rd(0), "xyzw", r(1), c(0))
        .f1i(SLTI, rd(2), "xyzw", r(1), c(0))
        .f1i(DPHI, rd(3), "xyzw", r(1), c(0))
        .f1i(DSTI, rd(4), "xyzw", r(1), c(0))
        .plain(END);
    let out = run(&p, &two([ONE, TWO, fb(3.0), NAN], [TWO, TWO, TWO, ONE]));
    assert_eq!(out.r[0], [ONE, ONE, 0, 0]);
    assert_eq!(out.r[2], [0, 0, ONE, 0]);
    assert_eq!(out.r[3], [NAN; 4]);
    assert_eq!(out.r[4], [ONE, fb(4.0), TWO, NAN]);
}

#[test]
fn sge_slt_dst() {
    let a = [ONE, TWO, NAN, fb(-1.0)];
    let b = [TWO, TWO, ONE, fb(-2.0)];
    assert_eq!(binary(SGE, a, b), [0, ONE, 0, ONE]);
    assert_eq!(binary(SLT, a, b), [ONE, 0, 0, 0]);
    assert_eq!(binary(DST, a, b), [ONE, fb(4.0), NAN, fb(-2.0)]);
}

#[test]
fn flr() {
    let mut p = Asm::default();
    p.f1u(FLR, rd(0), "xyzw", c(0)).plain(END);
    let out = run(&p, &cv(0, [fb(-0.5), fb(2.75), INF, sub()]));
    assert_eq!(out.r[0], [fb(-1.0), TWO, INF, 0]);
}

#[test]
fn ex2_lg2() {
    for (x, want) in [
        (0, ONE),
        (fb(3.0), fb(8.0)),
        (fb(-2.0), fb(0.25)),
        (INF, INF),
        (NINF, 0),
        (fb(64.0), INF),
        (NAN, NAN),
    ] {
        assert_eq!(unary(EX2, x), want, "ex2({x:#x})");
    }
    for (x, want) in [
        (ONE, 0),
        (fb(8.0), fb(3.0)),
        (fb(0.25), fb(-2.0)),
        (0, NINF),
        (INF, INF),
        (fb(-1.0), NAN),
        (NAN, NAN),
    ] {
        assert_eq!(unary(LG2, x), want, "lg2({x:#x})");
    }
}

#[test]
fn litp_clamps_and_sets_flags() {
    let mut p = Asm::default();
    p.f1u(LITP, rd(0), "xyzw", c(0)).plain(END);
    let out = run(&p, &cv(0, [fb(-1.0), fb(200.0), fb(5.0), fb(3.0)]));
    assert_eq!(out.r[0], [0, fb(128.0 - 1.0 / 256.0), 0, fb(3.0)]);
    assert_eq!(out.cmp, (false, true));
    let out = run(&p, &cv(0, [fb(0.5), fb(-200.0), 0, fb(-1.0)]));
    assert_eq!(out.r[0], [HALF, fb(-(128.0 - 1.0 / 256.0)), 0, 0]);
    assert_eq!(out.cmp, (true, false));
}

#[test]
fn inputs_round_to_f24() {
    let mut p = Asm::default();
    p.f1u(MOV, o(0), "xyzw", v(0)).plain(END);
    let x = 1.0f32 + 2f32.powi(-17);
    let y = 1.0f32 + 3.0 * 2f32.powi(-17);
    let inp = Inputs {
        v: vec![(0, [fb(x), fb(y), fb(1e-30), fb(-0.0)])],
        ..Inputs::default()
    };
    let out = run(&p, &inp);
    assert_eq!(out.o[0], [ONE, fb(1.0 + 2.0 * 2f32.powi(-16)), 0, 0]);
}

#[test]
fn add_and_mul_match_the_reference() {
    let mut rng = 0x1234_5678_9abc_def0u64;
    let mut next = || {
        rng ^= rng << 13;
        rng ^= rng >> 7;
        rng ^= rng << 17;
        rng
    };
    let mut cases = Vec::new();
    for _ in 0..64 {
        let mut pick = || {
            let w = next();
            let e = match w % 8 {
                0 => 1 + (w >> 8) as u32 % 4,
                1 => 0x7e - (w >> 8) as u32 % 3,
                _ => 0x30 + (w >> 8) as u32 % 0x20,
            };
            let m = (w >> 16) as u32 & 0xffff;
            let s = (w >> 40) as u32 & 1;
            f24::to_f32(s << 23 | e << 16 | m)
        };
        let a = [pick(), pick(), pick(), pick()];
        let b = [pick(), pick(), pick(), pick()];
        cases.push((a, b));
    }
    for (op, f) in [
        (ADD, f24::add as fn(u32, u32) -> u32),
        (MUL, f24::mul as fn(u32, u32) -> u32),
    ] {
        let mut p = Asm::default();
        p.f1u(MOV, rd(1), "xyzw", c(1))
            .f1(op, rd(0), "xyzw", c(0), r(1))
            .plain(END);
        let inps: Vec<Inputs> = cases.iter().map(|&(a, b)| two(a, b)).collect();
        let outs = run_batch(&p, &inps);
        for ((a, b), out) in cases.iter().zip(&outs) {
            for k in 0..4 {
                assert_eq!(
                    out.r[0][k],
                    f(a[k], b[k]),
                    "{op:#x} {:#x} {:#x}",
                    a[k],
                    b[k]
                );
            }
        }
    }
}

#[test]
fn add_rounds_ties_to_even() {
    let a = [ONE, ONE, fb(-1.0), fb(3.0)];
    let b = [
        fb(2f32.powi(-17)),
        fb(3.0 * 2f32.powi(-17)),
        fb(-(2f32.powi(-17))),
        fb(2f32.powi(-40)),
    ];
    assert_eq!(
        binary(ADD, a, b),
        [ONE, fb(1.0 + 2.0 * 2f32.powi(-16)), fb(-1.0), fb(3.0)]
    );
}

#[test]
fn overflow_saturates_to_inf() {
    let big = fb(2f32.powi(63));
    assert_eq!(
        binary(MUL, [big, big, 0, 0], [TWO, fb(-2.0), 0, 0]),
        [INF, NINF, 0, 0]
    );
    assert_eq!(binary(ADD, [big, 0, 0, 0], [big, 0, 0, 0]), [INF, 0, 0, 0]);
}
