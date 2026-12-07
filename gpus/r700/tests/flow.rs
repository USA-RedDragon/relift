//! Known answers for flow control: hand-encoded programs with stack,
//! branch, loop and call instructions and predicated ALU instructions,
//! translated in KAT form and run on the SPIR-V interpreter. Each expected
//! value is worked out by hand from AMD's R700-Family ISA document (§3.6,
//! §3.7, §4.10 and the §9.1 / §9.2 instruction pages); a test's comment
//! names the rules it follows. One invocation is a thread group of one
//! pixel, so "jump if all pixels fail" jumps when that pixel fails.

mod common;

use common::*;
use relift_gpu_r700::translate::{KAT_KILLED, KAT_OUT, Stage};

// CF_INST (§10.1).
const LOOP_START: u32 = 4;
const LOOP_END: u32 = 5;
const LOOP_START_DX10: u32 = 6;
const LOOP_START_NO_AL: u32 = 7;
const LOOP_CONTINUE: u32 = 8;
const LOOP_BREAK: u32 = 9;
const JUMP: u32 = 10;
const PUSH: u32 = 11;
const PUSH_ELSE: u32 = 12;
const ELSE: u32 = 13;
const POP: u32 = 14;
const POP_JUMP: u32 = 15;
const POP_PUSH: u32 = 16;
const POP_PUSH_ELSE: u32 = 17;
const CALL: u32 = 18;
const RETURN: u32 = 20;
const KILL: u32 = 24;
// CF_ALU_INST.
const ALU_PUSH_BEFORE: u32 = 9;
const ALU_POP_AFTER: u32 = 10;
const ALU_CONTINUE: u32 = 13;
const ALU_BREAK: u32 = 14;
const ALU_ELSE_AFTER: u32 = 15;
// ALU OP2.
const ADD: u32 = 0;
const MOV: u32 = 25;
const PRED_SETE: u32 = 32;
const PRED_SETGT: u32 = 33;
const PRED_SETNE: u32 = 35;
const PRED_SET_INV: u32 = 36;
const PRED_SET_POP: u32 = 37;
const PRED_SET_CLR: u32 = 38;
const PRED_SET_RESTORE: u32 = 39;
const PRED_SETGT_INT: u32 = 67;
const PRED_SETE_PUSH: u32 = 40;
const PRED_SETGT_PUSH: u32 = 41;
const PRED_SETNE_PUSH: u32 = 43;
const PRED_SETGE_PUSH_INT: u32 = 76;
const PRED_SETLT_PUSH_INT: u32 = 78;
const PRED_SETLE_PUSH_INT: u32 = 79;
const MOVA: u32 = 21;
const MOVA_FLOOR: u32 = 22;
const MOVA_INT: u32 = 24;
const KILLGT: u32 = 45;

const THREE: u32 = 0x4040_0000;
const FOUR: u32 = 0x4080_0000;
const FIVE: u32 = 0x40a0_0000;
const EIGHT: u32 = 0x4100_0000;

fn c(chan: u32) -> S {
    k(C0, chan)
}

fn c1(chan: u32) -> S {
    k(C0 + 1, chan)
}

fn one_s() -> S {
    k(249, 0)
}

fn group(a: Vec<A>) -> (Vec<A>, Vec<u32>) {
    (a, vec![])
}

fn exp(gpr: u32, base: u32, burst: u32) -> Cf {
    Cf::Exp {
        ty: 2,
        base,
        gpr,
        swizzle: XYZW,
        burst,
    }
}

/// Runs a vertex program with C0, C1 and flow constants; returns PARAM0..
fn run_vs(words: &[u32], c0: [u32; 4], c1v: [u32; 4], flow: Vec<(u32, [u32; 4])>) -> Vec<[u32; 4]> {
    let inp = Inputs {
        cfile: vec![(0, c0), (1, c1v)],
        flow,
        ..Inputs::default()
    };
    let out = run(words, &kat_options(Stage::Vertex), &inp);
    out[KAT_OUT as usize..KAT_OUT as usize + 8].to_vec()
}

const A1: u32 = 0x1111_1111;
const A2: u32 = 0x2222_2222;
const A3: u32 = 0x3333_3333;

/// if (c0.x > c0.y) R1.x = c1.x else R1.x = c1.y, with ALU_PUSH_BEFORE +
/// PRED_SETGT (UPDATE_EXEC_MASK), JUMP, ELSE and POP (§3.7.2, §9.1, Table
/// 3.7: PRED_SET* with exec mask update puts failing pixels in
/// inactive-branch; ELSE swaps active and inactive-branch where the last
/// push was active). PRED_SETGT's dst is 0.0 where it executes, else 1.0
/// (§9.2 PRED_SETGT).
#[test]
fn if_else() {
    let w = assemble(&[
        Cf::AluAs(
            ALU_PUSH_BEFORE,
            vec![group(vec![
                op2(PRED_SETGT, 2, 0, c(0), c(1)).upd_exec().upd_pred(),
            ])],
        ),
        fl(JUMP, 3),
        Cf::Alu(vec![group(vec![op2(MOV, 1, 0, c1(0), S::default())])]),
        fl(ELSE, 5),
        Cf::Alu(vec![group(vec![op2(MOV, 1, 0, c1(1), S::default())])]),
        fl_pop(POP, 0, 1),
        exp(1, 0, 1),
    ]);
    let c1v = [A1, A2, 0, 0];
    // 2 > 1: then side; PRED dst 0.0.
    let o = run_vs(&w, [TWO, ONE, 0, 0], c1v, vec![]);
    assert_eq!(o[0], [A1, 0, 0, 0]);
    assert_eq!(o[1], [0, 0, 0, 0]);
    // 1 > 2 fails: else side; dst 1.0.
    let o = run_vs(&w, [ONE, TWO, 0, 0], c1v, vec![]);
    assert_eq!(o[0], [A2, 0, 0, 0]);
    assert_eq!(o[1], [ONE, 0, 0, 0]);
    // NaN compares false: else side.
    let o = run_vs(&w, [NAN, ONE, 0, 0], c1v, vec![]);
    assert_eq!(o[0], [A2, 0, 0, 0]);
    // Equal: GT fails.
    let o = run_vs(&w, [ONE, ONE, 0, 0], c1v, vec![]);
    assert_eq!(o[0], [A2, 0, 0, 0]);
}

/// if (x > y) { if (z > w) R1.x = c1.x; R1.y = c1.y } else R1.z = c1.z:
/// the inner JUMP skips to the inner POP when the inner test fails, the
/// outer ELSE sees the outer push's saved state (§3.7.2).
#[test]
fn nested_if() {
    let w = assemble(&[
        Cf::AluAs(
            ALU_PUSH_BEFORE,
            vec![group(vec![
                op2(PRED_SETGT, 2, 0, c(0), c(1)).upd_exec().nowrite(),
            ])],
        ),
        fl(JUMP, 7),
        Cf::AluAs(
            ALU_PUSH_BEFORE,
            vec![group(vec![
                op2(PRED_SETGT, 2, 0, c(2), c(3)).upd_exec().nowrite(),
            ])],
        ),
        fl(JUMP, 5),
        Cf::Alu(vec![group(vec![op2(MOV, 1, 0, c1(0), S::default())])]),
        fl_pop(POP, 0, 1),
        Cf::Alu(vec![group(vec![op2(MOV, 1, 1, c1(1), S::default())])]),
        fl(ELSE, 9),
        Cf::Alu(vec![group(vec![op2(MOV, 1, 2, c1(2), S::default())])]),
        fl_pop(POP, 0, 1),
        exp(1, 0, 0),
    ]);
    let c1v = [A1, A2, A3, 0];
    let cases = [
        ([TWO, ONE, TWO, ONE], [A1, A2, 0, 0]),
        ([TWO, ONE, ONE, TWO], [0, A2, 0, 0]),
        ([ONE, TWO, TWO, ONE], [0, 0, A3, 0]),
        ([ONE, TWO, ONE, TWO], [0, 0, A3, 0]),
    ];
    for (c0, want) in cases {
        assert_eq!(run_vs(&w, c0, c1v, vec![])[0], want, "{c0:x?}");
    }
}

/// PRED_SEL (§4.10): UPDATE_PRED takes effect on the next group; a
/// predicated-off instruction writes no GPR and leaves PV as it was
/// (here PV.x keeps PRED_SETGT's dst). No exec-mask update, so the
/// program stays straight-line.
#[test]
fn pred_sel() {
    let w = assemble(&[
        Cf::Alu(vec![
            group(vec![op2(PRED_SETGT, 2, 0, c(0), c(1)).upd_pred()]),
            group(vec![
                op2(MOV, 1, 0, c1(0), S::default()).pred(true),
                op2(MOV, 1, 1, c1(1), S::default()).pred(false),
                op2(MOV, 1, 2, c1(2), S::default()),
            ]),
            group(vec![op2(MOV, 1, 3, k(PV, 0), S::default())]),
        ]),
        exp(1, 0, 1),
    ]);
    let c1v = [A1, A2, A3, 0];
    let o = run_vs(&w, [TWO, ONE, 0, 0], c1v, vec![]);
    assert_eq!(o[0], [A1, 0, A3, A1]);
    assert_eq!(o[1][0], 0);
    let o = run_vs(&w, [ONE, TWO, 0, 0], c1v, vec![]);
    // PV.x: the off MOV leaves PRED_SETGT's 1.0.
    assert_eq!(o[0], [0, A2, A3, ONE]);
    assert_eq!(o[1][0], ONE);
}

/// PRED_SET_INV, PRED_SET_POP, PRED_SET_CLR, PRED_SET_RESTORE and
/// PRED_SETGT_INT dst values (§9.2 pages), and PRED_SET_POP's predicate
/// (execute when src0 <= src1).
#[test]
fn pred_set_values() {
    let prog = |a: A| {
        assemble(&[
            Cf::Alu(vec![
                group(vec![a.upd_pred()]),
                group(vec![op2(MOV, 2, 0, c1(0), S::default()).pred(true)]),
            ]),
            exp(1, 0, 1),
        ])
    };
    let r = |a: A, c0: [u32; 4]| {
        let o = run_vs(&prog(a), c0, [A1, 0, 0, 0], vec![]);
        (o[0][0], o[1][0] == A1)
    };
    let inv = op2(PRED_SET_INV, 1, 0, c(0), S::default());
    assert_eq!(r(inv, [ONE, 0, 0, 0]), (0, true));
    assert_eq!(r(inv, [0, 0, 0, 0]), (ONE, false));
    assert_eq!(r(inv, [TWO, 0, 0, 0]), (TWO, false));
    let pop = op2(PRED_SET_POP, 1, 0, c(0), c(1));
    assert_eq!(r(pop, [THREE, ONE, 0, 0]), (TWO, false));
    assert_eq!(r(pop, [ONE, THREE, 0, 0]), (0, true));
    let clr = op2(PRED_SET_CLR, 1, 0, S::default(), S::default());
    assert_eq!(r(clr, [0; 4]), (MAX, false));
    let rst = op2(PRED_SET_RESTORE, 1, 0, c(0), S::default());
    assert_eq!(r(rst, [0, 0, 0, 0]), (0, true));
    assert_eq!(r(rst, [FIVE, 0, 0, 0]), (FIVE, false));
    // Signed: -1 > 1 fails.
    let gti = op2(PRED_SETGT_INT, 1, 0, c(0), c(1));
    assert_eq!(r(gti, [u32::MAX, 1, 0, 0]), (ONE, false));
    assert_eq!(r(gti, [2, 1, 0, 0]), (0, true));
}

/// KILLGT inside an if: an inactive pixel does not run the clause, so it
/// is not killed (§3.6.3: ALU clauses execute pixels by the active mask);
/// CF KILL with COND_BOOL kills where the boolean is set (§9.1 KILL,
/// §3.6.3).
#[test]
fn kill_in_branch() {
    let w = assemble(&[
        Cf::AluAs(
            ALU_PUSH_BEFORE,
            vec![group(vec![
                op2(PRED_SETGT, 2, 0, c(0), c(1)).upd_exec().nowrite(),
            ])],
        ),
        fl(JUMP, 3),
        Cf::Alu(vec![group(vec![op2(KILLGT, 2, 0, c(2), c(3)).nowrite()])]),
        fl_pop(POP, 0, 1),
        Cf::Exp {
            ty: 0,
            base: 0,
            gpr: 0,
            swizzle: XYZW,
            burst: 0,
        },
    ]);
    let run_ps = |w: &[u32], c0: [u32; 4], b: u32| {
        let inp = Inputs {
            cfile: vec![(0, c0)],
            io: vec![(0, [A1, A2, A3, 0])],
            flow: vec![(8, [b, 0, 0, 0])],
            ..Inputs::default()
        };
        let mut o = kat_options(Stage::Pixel);
        o.ps_inputs = vec![relift_gpu_r700::translate::PsInput::of(0)];
        let out = run(w, &o, &inp);
        (out[KAT_KILLED as usize][0], out[KAT_OUT as usize])
    };
    // Branch taken, kill test passes: killed, nothing exported.
    assert_eq!(run_ps(&w, [TWO, ONE, TWO, ONE], 0), (1, [0; 4]));
    // Branch taken, kill test fails: exported.
    assert_eq!(run_ps(&w, [TWO, ONE, ONE, TWO], 0), (0, [A1, A2, A3, 0]));
    // Branch not taken: the KILL does not run.
    assert_eq!(run_ps(&w, [ONE, TWO, TWO, ONE], 0), (0, [A1, A2, A3, 0]));
    // CF KILL, COND_BOOL on boolean 4.
    let w = assemble(&[
        Cf::Flow(F {
            inst: KILL,
            addr: 1,
            cond: 2,
            cf_const: 4,
            ..F::default()
        }),
        Cf::Exp {
            ty: 0,
            base: 0,
            gpr: 0,
            swizzle: XYZW,
            burst: 0,
        },
    ]);
    assert_eq!(run_ps(&w, [0; 4], 1 << 4).0, 1);
    assert_eq!(run_ps(&w, [0; 4], 1 << 3), (0, [A1, A2, A3, 0]));
}

/// SQ_LOOP_CONST word: COUNT [11:0], INIT [23:12], INC [31:24].
fn loop_const(count: u32, init: u32, inc: u32) -> u32 {
    count | init << 12 | inc << 24
}

/// A DX9 loop (LOOP_START / LOOP_END, §3.7.3): COUNT iterations, aL from
/// INIT stepping by INC at each LOOP_END; R1.x counts iterations, R1.y
/// sums R[aL].z (source relative to aL, §4.6.1) and R[aL + 4].w gets the
/// iteration number (destination relative to aL). COUNT 0 skips the loop
/// (LOOP_START jumps to ADDR).
#[test]
fn dx9_loop_al() {
    let lit = |v: u32| (vec![op2(MOV, 0, 2, k(LIT, 0), S::default())], vec![v, 0]);
    let set = |g: u32, v: u32| {
        let (mut a, l) = lit(v);
        a[0].dst = g;
        (a, l)
    };
    let w = assemble(&[
        Cf::Alu(vec![set(2, ONE), set(3, TWO), set(4, FOUR), set(5, EIGHT)]),
        Cf::Flow(F {
            inst: LOOP_START,
            addr: 4,
            cf_const: 5,
            ..F::default()
        }),
        Cf::Alu(vec![
            group(vec![
                op2(ADD, 1, 0, r(1, 0), one_s()),
                op2(ADD, 1, 1, r(1, 1), r(0, 2)).src_al(1),
            ]),
            group(vec![op2(MOV, 4, 3, r(1, 0), S::default()).dst_al()]),
        ]),
        fl(LOOP_END, 2),
        exp(1, 0, 0),
        exp(6, 1, 3),
    ]);
    // Constant 5 is element 1, component 1.
    let run_l = |word: u32| run_vs(&w, [0; 4], [0; 4], vec![(1, [0, word, 0, 0])]);
    // aL = 2, 3, 4, 5: R1.y = 1 + 2 + 4 + 8 = 15; R6.w..R9.w = 1..4.
    let o = run_l(loop_const(4, 2, 1));
    assert_eq!(o[0], [FOUR, 0x4170_0000, 0, 0]);
    let iters = [ONE, TWO, THREE, FOUR];
    for (j, v) in iters.iter().enumerate() {
        assert_eq!(o[1 + j][3], *v, "R{}.w", 6 + j);
    }
    // INC = 0xff is -1: aL = 5, 4, 3, 2; R9.w gets iteration 1.
    let o = run_l(loop_const(4, 5, 0xff));
    assert_eq!(o[0], [FOUR, 0x4170_0000, 0, 0]);
    for (j, v) in iters.iter().rev().enumerate() {
        assert_eq!(o[1 + j][3], *v, "R{}.w", 6 + j);
    }
    // Two iterations from aL = 3: 2 + 4.
    let o = run_l(loop_const(2, 3, 1));
    assert_eq!(o[0], [TWO, 0x40c0_0000, 0, 0]);
    // COUNT 0: never entered.
    let o = run_l(loop_const(0, 2, 1));
    assert_eq!(o[0], [0; 4]);
}

/// ALU_BREAK (§9.1: PUSH, ALU, ELSE, BREAK, POP: pixels failing the
/// PRED_SET* break) in a repeat loop (LOOP_START_NO_AL, §3.7.5) and a DX10
/// loop (LOOP_START_DX10, §3.7.4, ends only by break): R1.x counts up and
/// the loop breaks once !(c0.x > R1.x).
#[test]
fn alu_break() {
    for start in [LOOP_START_NO_AL, LOOP_START_DX10] {
        let w = assemble(&[
            Cf::Flow(F {
                inst: start,
                addr: 4,
                cf_const: 1,
                ..F::default()
            }),
            Cf::Alu(vec![group(vec![op2(ADD, 1, 0, r(1, 0), one_s())])]),
            Cf::AluAs(
                ALU_BREAK,
                vec![group(vec![
                    op2(PRED_SETGT, 2, 0, c(0), r(1, 0)).upd_exec().nowrite(),
                ])],
            ),
            fl(LOOP_END, 1),
            exp(1, 0, 0),
        ]);
        let flow = vec![(0, [0, loop_const(10, 0, 0), 0, 0])];
        let o = run_vs(&w, [THREE, 0, 0, 0], [0; 4], flow.clone());
        assert_eq!(o[0][0], THREE, "loop {start}");
        if start == LOOP_START_NO_AL {
            // The count ends it first: 10 iterations.
            let o = run_vs(&w, [0x42c8_0000, 0, 0, 0], [0; 4], flow);
            assert_eq!(o[0][0], 0x4120_0000);
        }
    }
}

/// ALU_CONTINUE (pixels failing the PRED_SET* skip to the next iteration)
/// and CF LOOP_CONTINUE / LOOP_BREAK with the stack popped back to the
/// loop's level (Table 3.7) and inactive-continue pixels reactivated by
/// LOOP_END (§3.7.3). Five iterations, R1.x = 1..5; R1.y counts the
/// iterations whose R1.x != c0.x.
#[test]
fn continue_and_break() {
    let flow = vec![(0, [0, loop_const(5, 0, 0), 0, 0])];
    // ALU_CONTINUE: PRED_SETNE fails where R1.x == c0.x.
    let w = assemble(&[
        Cf::Flow(F {
            inst: LOOP_START_NO_AL,
            addr: 5,
            cf_const: 1,
            ..F::default()
        }),
        Cf::Alu(vec![group(vec![op2(ADD, 1, 0, r(1, 0), one_s())])]),
        Cf::AluAs(
            ALU_CONTINUE,
            vec![group(vec![
                op2(PRED_SETNE, 2, 0, r(1, 0), c(0)).upd_exec().nowrite(),
            ])],
        ),
        Cf::Alu(vec![group(vec![op2(ADD, 1, 1, r(1, 1), one_s())])]),
        fl(LOOP_END, 1),
        exp(1, 0, 0),
    ]);
    let o = run_vs(&w, [TWO, 0, 0, 0], [0; 4], flow.clone());
    assert_eq!(&o[0][..2], &[FIVE, FOUR]);
    // CF LOOP_CONTINUE inside an if (R1.x == c0.x), then POP.
    let body = |inst: u32| {
        assemble(&[
            Cf::Flow(F {
                inst: LOOP_START_NO_AL,
                addr: 7,
                cf_const: 1,
                ..F::default()
            }),
            Cf::Alu(vec![group(vec![op2(ADD, 1, 0, r(1, 0), one_s())])]),
            Cf::AluAs(
                ALU_PUSH_BEFORE,
                vec![group(vec![
                    op2(PRED_SETE, 2, 0, r(1, 0), c(0)).upd_exec().nowrite(),
                ])],
            ),
            fl(inst, 6),
            fl_pop(POP, 0, 1),
            Cf::Alu(vec![group(vec![op2(ADD, 1, 1, r(1, 1), one_s())])]),
            fl(LOOP_END, 1),
            exp(1, 0, 0),
        ])
    };
    let o = run_vs(&body(LOOP_CONTINUE), [TWO, 0, 0, 0], [0; 4], flow.clone());
    assert_eq!(&o[0][..2], &[FIVE, FOUR]);
    // LOOP_BREAK: R1.x stops at 2; R1.y counted iteration 1 only.
    let o = run_vs(&body(LOOP_BREAK), [TWO, 0, 0, 0], [0; 4], flow.clone());
    assert_eq!(&o[0][..2], &[TWO, ONE]);
    // Never equal: all five iterations count.
    let o = run_vs(&body(LOOP_BREAK), [0x4120_0000, 0, 0, 0], [0; 4], flow);
    assert_eq!(&o[0][..2], &[FIVE, FIVE]);
}

/// CALL / RETURN to a subroutine after END_OF_PROGRAM (§3.7.6): a CALL
/// with COND_BOOL runs only when SQ_BOOL_CONST bit CF_CONST is set,
/// COND_NOT_BOOL when clear; a call past nesting depth 32 is ignored.
#[test]
fn call_return() {
    let prog = |cond: u32, call_count: u32| {
        assemble_eop(
            &[
                Cf::Flow(F {
                    inst: CALL,
                    addr: 3,
                    call_count: 1,
                    ..F::default()
                }),
                Cf::Flow(F {
                    inst: CALL,
                    addr: 3,
                    cond,
                    cf_const: 3,
                    call_count,
                    ..F::default()
                }),
                exp(1, 0, 0),
                Cf::Alu(vec![group(vec![op2(ADD, 1, 0, r(1, 0), one_s())])]),
                fl(RETURN, 0),
            ],
            2,
        )
    };
    let b = |bits: u32| vec![(8, [bits, 0, 0, 0])];
    let x = |w: &[u32], bits: u32| run_vs(w, [0; 4], [0; 4], b(bits))[0][0];
    assert_eq!(x(&prog(2, 1), 1 << 3), TWO);
    assert_eq!(x(&prog(2, 1), 1 << 2), ONE);
    assert_eq!(x(&prog(3, 1), 1 << 2), TWO);
    assert_eq!(x(&prog(3, 1), 1 << 3), ONE);
    // The first call's depth is restored by its RETURN: 0 + 33 > 32
    // skips the second call, 0 + 32 does not.
    assert_eq!(x(&prog(0, 33), 0), ONE);
    assert_eq!(x(&prog(0, 32), 0), TWO);
}

/// PUSH with COND_BOOL / COND_NOT_BOOL: when the test fails it jumps
/// without pushing (§9.1 PUSH); POP restores (§9.1 POP).
#[test]
fn push_bool() {
    let prog = |cond: u32| {
        assemble(&[
            Cf::Flow(F {
                inst: PUSH,
                addr: 3,
                cond,
                cf_const: 7,
                ..F::default()
            }),
            Cf::Alu(vec![group(vec![op2(MOV, 1, 0, c1(0), S::default())])]),
            fl_pop(POP, 0, 1),
            Cf::Alu(vec![group(vec![op2(MOV, 1, 1, c1(1), S::default())])]),
            exp(1, 0, 0),
        ])
    };
    let x = |cond, bits: u32| {
        run_vs(
            &prog(cond),
            [0; 4],
            [A1, A2, 0, 0],
            vec![(8, [bits, 0, 0, 0])],
        )[0]
    };
    assert_eq!(x(2, 1 << 7), [A1, A2, 0, 0]);
    assert_eq!(x(2, 0), [0, A2, 0, 0]);
    assert_eq!(x(3, 0), [A1, A2, 0, 0]);
    assert_eq!(x(3, 1 << 7), [0, A2, 0, 0]);
}

/// ALU_POP_AFTER closes an if (Table 3.7: ALU, POP): the export after it
/// runs for every pixel.
#[test]
fn alu_pop_after() {
    let w = assemble(&[
        Cf::AluAs(
            ALU_PUSH_BEFORE,
            vec![group(vec![
                op2(PRED_SETGT, 2, 0, c(0), c(1)).upd_exec().nowrite(),
            ])],
        ),
        Cf::AluAs(
            ALU_POP_AFTER,
            vec![group(vec![op2(MOV, 1, 0, c1(0), S::default())])],
        ),
        Cf::Alu(vec![group(vec![op2(MOV, 1, 1, c1(1), S::default())])]),
        exp(1, 0, 0),
    ]);
    let c1v = [A1, A2, 0, 0];
    assert_eq!(run_vs(&w, [TWO, ONE, 0, 0], c1v, vec![])[0], [A1, A2, 0, 0]);
    assert_eq!(run_vs(&w, [ONE, TWO, 0, 0], c1v, vec![])[0], [0, A2, 0, 0]);
}

/// Refused: an AR index with no MOVA* earlier in the clause (§4.6.1:
/// "never valid on the first instruction of a clause"), a MOVA* that
/// writes a GPR (undefined, §4.9.5) and AR indexing in a MOVA* group.
#[test]
fn refused() {
    let tr = |w: &[u32]| {
        let p = relift_gpu_r700::decode(w).unwrap();
        relift_gpu_r700::translate(&p, &kat_options(Stage::Vertex))
    };
    let mut a = op2(MOV, 1, 0, r(2, 0), S::default());
    a.src_rel[0] = true;
    assert!(tr(&assemble(&[Cf::Alu(vec![group(vec![a])]), exp(1, 0, 0)])).is_err());
    let m = op2(MOVA_INT, 1, 0, c(0), S::default());
    assert!(tr(&assemble(&[Cf::Alu(vec![group(vec![m])]), exp(1, 0, 0)])).is_err());
    let w = assemble(&[
        Cf::Alu(vec![
            group(vec![m.nowrite()]),
            group(vec![m.nowrite(), op2(MOV, 1, 1, r(2, 0), S::default())]),
        ]),
        exp(1, 0, 0),
    ]);
    assert!(tr(&w).is_ok());
    let mut b = op2(MOV, 1, 1, r(2, 0), S::default());
    b.src_rel[0] = true;
    let w = assemble(&[
        Cf::Alu(vec![group(vec![m.nowrite()]), group(vec![m.nowrite(), b])]),
        exp(1, 0, 0),
    ]);
    assert!(tr(&w).is_err());
}

/// The two lowerings: a program whose CF graph is structured becomes
/// SPIR-V selections and loops (and `run` checks it against the dispatch
/// loop); a subroutine that pushes the stack (here an if inside it,
/// ALU_PUSH_BEFORE then ALU_POP_AFTER) keeps the dispatch loop, since its
/// RETURN pops whatever entry is on top (§3.7.6). R1.x = c1.x when c0.x >
/// c0.y; R1.y = c1.y after the RETURN in every case.
#[test]
fn flow_paths() {
    use relift_gpu_r700::{FlowPath, flow_path};
    let w = assemble_eop(
        &[
            Cf::Flow(F {
                inst: CALL,
                addr: 3,
                call_count: 1,
                ..F::default()
            }),
            Cf::Alu(vec![group(vec![op2(MOV, 1, 1, c1(1), S::default())])]),
            exp(1, 0, 0),
            Cf::AluAs(
                ALU_PUSH_BEFORE,
                vec![group(vec![
                    op2(PRED_SETGT, 2, 0, c(0), c(1)).upd_exec().nowrite(),
                ])],
            ),
            Cf::AluAs(
                ALU_POP_AFTER,
                vec![group(vec![op2(MOV, 1, 0, c1(0), S::default())])],
            ),
            fl(RETURN, 0),
        ],
        2,
    );
    let p = relift_gpu_r700::decode(&w).unwrap();
    assert_eq!(flow_path(&p), FlowPath::Dispatch);
    let c1v = [A1, A2, 0, 0];
    assert_eq!(run_vs(&w, [TWO, ONE, 0, 0], c1v, vec![])[0], [A1, A2, 0, 0]);
    assert_eq!(run_vs(&w, [ONE, TWO, 0, 0], c1v, vec![])[0], [0, A2, 0, 0]);
    // The same if in the main program is structured.
    let w = assemble(&[
        Cf::AluAs(
            ALU_PUSH_BEFORE,
            vec![group(vec![
                op2(PRED_SETGT, 2, 0, c(0), c(1)).upd_exec().nowrite(),
            ])],
        ),
        Cf::AluAs(
            ALU_POP_AFTER,
            vec![group(vec![op2(MOV, 1, 0, c1(0), S::default())])],
        ),
        exp(1, 0, 0),
    ]);
    let p = relift_gpu_r700::decode(&w).unwrap();
    assert_eq!(flow_path(&p), FlowPath::Structured);
}

/// Nested DX9 loops: relative addressing uses the innermost loop's aL and
/// the outer loop's comes back when the inner loop exits (§3.7.3; LOOP_END
/// pops the loop state). Outer: 2 iterations, aL = 0, 1; inner: 3
/// iterations from aL = 5. R1.x counts inner iterations (2 * 3 = 6); R1.y
/// adds R[aL + 2].z after each inner loop: R2.z + R3.z = 1 + 2 = 3.
#[test]
fn nested_loops_restore_al() {
    let set = |g: u32, v: u32| (vec![op2(MOV, g, 2, k(LIT, 0), S::default())], vec![v, 0]);
    let w = assemble(&[
        Cf::Alu(vec![set(2, ONE), set(3, TWO), set(7, EIGHT)]),
        Cf::Flow(F {
            inst: LOOP_START,
            addr: 7,
            cf_const: 0,
            ..F::default()
        }),
        Cf::Flow(F {
            inst: LOOP_START,
            addr: 5,
            cf_const: 1,
            ..F::default()
        }),
        Cf::Alu(vec![group(vec![op2(ADD, 1, 0, r(1, 0), one_s())])]),
        fl(LOOP_END, 3),
        Cf::Alu(vec![group(vec![
            op2(ADD, 1, 1, r(1, 1), r(2, 2)).src_al(1),
        ])]),
        fl(LOOP_END, 2),
        exp(1, 0, 0),
    ]);
    let flow = vec![(0, [loop_const(2, 0, 1), loop_const(3, 5, 1), 0, 0])];
    let o = run_vs(&w, [0; 4], [0; 4], flow);
    assert_eq!(&o[0][..2], &[0x40c0_0000, THREE]);
}

/// The R1.x/R1.y/R1.z results of `w` for c0 = (x, y, z, w), c1 = (A1, A2,
/// A3, 0) and SQ_BOOL_CONST `bits`.
fn xyz(w: &[u32], c0: [u32; 4], bits: u32) -> [u32; 3] {
    let o = run_vs(w, c0, [A1, A2, A3, 0], vec![(8, [bits, 0, 0, 0])]);
    [o[0][0], o[0][1], o[0][2]]
}

fn mov1(e: u32) -> Cf {
    Cf::Alu(vec![group(vec![op2(MOV, 1, e, c1(e), S::default())])])
}

fn push_gt(lhs: u32, rhs: u32) -> Cf {
    Cf::AluAs(
        ALU_PUSH_BEFORE,
        vec![group(vec![
            op2(PRED_SETGT, 2, 0, c(lhs), c(rhs)).upd_exec().nowrite(),
        ])],
    )
}

/// POP_JUMP (§10.1 CF_INST 15: pop, then JUMP with pop count 0): the
/// pixel the if turned off is active again after the pop, and the jump
/// follows COND_BOOL. R1.x = c1.x inside `if (x > y)`; R1.y = c1.y unless
/// boolean 2 is clear.
#[test]
fn pop_jump() {
    let w = assemble(&[
        push_gt(0, 1),
        mov1(0),
        Cf::Flow(F {
            inst: POP_JUMP,
            addr: 4,
            pop: 1,
            cond: 2,
            cf_const: 2,
            ..F::default()
        }),
        mov1(1),
        exp(1, 0, 0),
    ]);
    assert_eq!(xyz(&w, [TWO, ONE, 0, 0], 1 << 2), [A1, A2, 0]);
    assert_eq!(xyz(&w, [TWO, ONE, 0, 0], 0), [A1, 0, 0]);
    assert_eq!(xyz(&w, [ONE, TWO, 0, 0], 1 << 2), [0, A2, 0]);
    assert_eq!(xyz(&w, [ONE, TWO, 0, 0], 0), [0, 0, 0]);
}

/// POP_PUSH (§10.1 CF_INST 16: pop, then PUSH with pop count 0): closes
/// `if (x > y) R1.x` and opens `if (bool 2) R1.y` in one instruction; a
/// failing test jumps past the POP without pushing (§9.1 PUSH). R1.z after
/// both.
#[test]
fn pop_push() {
    let w = assemble(&[
        push_gt(0, 1),
        mov1(0),
        Cf::Flow(F {
            inst: POP_PUSH,
            addr: 5,
            pop: 1,
            cond: 2,
            cf_const: 2,
            ..F::default()
        }),
        mov1(1),
        fl_pop(POP, 0, 1),
        mov1(2),
        exp(1, 0, 0),
    ]);
    for (c0, gt) in [([TWO, ONE, 0, 0], true), ([ONE, TWO, 0, 0], false)] {
        for b in [true, false] {
            let want = [if gt { A1 } else { 0 }, if b { A2 } else { 0 }, A3];
            assert_eq!(xyz(&w, c0, u32::from(b) << 2), want, "gt {gt} bool {b}");
        }
    }
}

/// PUSH_ELSE (§9.1 PUSH_ELSE, Table 3.7: push always, then the ELSE
/// operation, jump when no pixel is left active): `if (x > y) R1.x else
/// R1.y`, then one POP of both entries; R1.z after it.
#[test]
fn push_else() {
    let w = assemble(&[
        push_gt(0, 1),
        mov1(0),
        fl(PUSH_ELSE, 4),
        mov1(1),
        fl_pop(POP, 0, 2),
        mov1(2),
        exp(1, 0, 0),
    ]);
    assert_eq!(xyz(&w, [TWO, ONE, 0, 0], 0), [A1, 0, A3]);
    assert_eq!(xyz(&w, [ONE, TWO, 0, 0], 0), [0, A2, A3]);
}

/// POP_PUSH_ELSE (§10.1 CF_INST 17: pop, then PUSH_ELSE): `if (z > w) {
/// if (x > y) R1.x } else R1.y`, the inner if closed and the outer else
/// opened by one instruction; one POP of two entries closes it.
#[test]
fn pop_push_else() {
    let w = assemble(&[
        push_gt(2, 3),
        push_gt(0, 1),
        mov1(0),
        Cf::Flow(F {
            inst: POP_PUSH_ELSE,
            addr: 5,
            pop: 1,
            ..F::default()
        }),
        mov1(1),
        fl_pop(POP, 0, 2),
        mov1(2),
        exp(1, 0, 0),
    ]);
    assert_eq!(xyz(&w, [TWO, ONE, TWO, ONE], 0), [A1, 0, A3]);
    assert_eq!(xyz(&w, [ONE, TWO, TWO, ONE], 0), [0, 0, A3]);
    assert_eq!(xyz(&w, [TWO, ONE, ONE, TWO], 0), [0, A2, A3]);
    assert_eq!(xyz(&w, [ONE, TWO, ONE, TWO], 0), [0, A2, A3]);
}

/// ALU_ELSE_AFTER (§9.1 page, §10.1 CF_ALU_INST 15): the clause, then an
/// ELSE (no pop). Without a PRED_SET* it ends the then side of an if
/// (Cemu and decaf-emu run it as ALU then ELSE); with one, the clause
/// pushes first (its page) and the ELSE inverts the PRED_SET*'s result.
#[test]
fn alu_else_after() {
    let w = assemble(&[
        push_gt(0, 1),
        Cf::AluAs(
            ALU_ELSE_AFTER,
            vec![group(vec![op2(MOV, 1, 0, c1(0), S::default())])],
        ),
        Cf::AluAs(
            ALU_POP_AFTER,
            vec![group(vec![op2(MOV, 1, 1, c1(1), S::default())])],
        ),
        mov1(2),
        exp(1, 0, 0),
    ]);
    assert_eq!(xyz(&w, [TWO, ONE, 0, 0], 0), [A1, 0, A3]);
    assert_eq!(xyz(&w, [ONE, TWO, 0, 0], 0), [0, A2, A3]);
    let w = assemble(&[
        Cf::AluAs(
            ALU_ELSE_AFTER,
            vec![group(vec![
                op2(PRED_SETGT, 2, 0, c(0), c(1)).upd_exec().nowrite(),
            ])],
        ),
        Cf::AluAs(
            ALU_POP_AFTER,
            vec![group(vec![op2(MOV, 1, 0, c1(0), S::default())])],
        ),
        mov1(1),
        exp(1, 0, 0),
    ]);
    assert_eq!(xyz(&w, [TWO, ONE, 0, 0], 0), [0, A2, 0]);
    assert_eq!(xyz(&w, [ONE, TWO, 0, 0], 0), [A1, A2, 0]);
}

/// The PRED_SET*_PUSH* counters (§9.2 pages): execute (dst 0.0) when src1
/// compares with zero and src0 is 0.0, else dst = src0 + 1.0. Float forms
/// compare floats (SETNE unordered), _INT forms signed integers.
#[test]
fn pred_set_push_counters() {
    let prog = |a: A| {
        assemble(&[
            Cf::Alu(vec![
                group(vec![a.upd_pred()]),
                group(vec![op2(MOV, 2, 0, c1(0), S::default()).pred(true)]),
            ]),
            exp(1, 0, 1),
        ])
    };
    let r = |inst: u32, s0: u32, s1: u32| {
        let o = run_vs(
            &prog(op2(inst, 1, 0, c(0), c(1))),
            [s0, s1, 0, 0],
            [A1, 0, 0, 0],
            vec![],
        );
        (o[0][0], o[1][0] == A1)
    };
    // Counter 0, test passes: execute.
    assert_eq!(r(PRED_SETE_PUSH, 0, 0), (0, true));
    assert_eq!(r(PRED_SETE_PUSH, 0x8000_0000, 0x8000_0000), (0, true));
    // Counter 0, test fails: 0 + 1.
    assert_eq!(r(PRED_SETE_PUSH, 0, ONE), (ONE, false));
    // Counter 1 (already skipping): 2 whatever the test.
    assert_eq!(r(PRED_SETGT_PUSH, ONE, ONE), (TWO, false));
    assert_eq!(r(PRED_SETGT_PUSH, 0, ONE), (0, true));
    assert_eq!(r(PRED_SETGT_PUSH, 0, NAN), (ONE, false));
    assert_eq!(r(PRED_SETNE_PUSH, 0, NAN), (0, true));
    // Integer src1: -1 >= 0 fails, < 0 and <= 0 pass.
    assert_eq!(r(PRED_SETGE_PUSH_INT, 0, u32::MAX), (ONE, false));
    assert_eq!(r(PRED_SETLT_PUSH_INT, 0, u32::MAX), (0, true));
    assert_eq!(r(PRED_SETLE_PUSH_INT, 0, 0), (0, true));
    assert_eq!(r(PRED_SETLE_PUSH_INT, 0, 1), (ONE, false));
}

/// AR relative addressing (§4.6.1, Table 4.2; §9.2 MOVA, MOVA_FLOOR,
/// MOVA_INT): a GPR operand adds AR.X whatever the AR mode, a constant
/// operand the mode's element; MOVA rounds by FLOOR(x + 0.5), MOVA_FLOOR
/// floors, MOVA_INT takes the integer, and a value outside [-256, 255]
/// (NaN too) becomes -256, so c[0 + AR] reads past c[0] and gives 0 rather
/// than the clamped c[255] (decaf-emu clamps to 255; Cemu follows the
/// page). AR is set from the next group on.
#[test]
fn ar_relative() {
    let ar_src = |s: S, mode: u32| {
        let mut a = op2(MOV, 1, 0, s, S::default());
        a.index_mode = mode;
        a.src_rel[0] = true;
        a
    };
    // R3..R5.x = 30, 40, 50 (literals); c0 = (a, b, _, _) for the MOVAs;
    // c[k] = 100 + k for k in 2..8 and c255 = 7.
    let lit = |g: u32, v: u32| (vec![op2(MOV, g, 0, k(LIT, 0), S::default())], vec![v, 0]);
    let prog = |mova: u32, read: A| {
        assemble(&[
            Cf::Alu(vec![
                lit(3, 30),
                lit(4, 40),
                lit(5, 50),
                group(vec![
                    op2(mova, 0, 0, c(0), S::default()).nowrite(),
                    op2(mova, 0, 1, c(1), S::default()).nowrite(),
                ]),
                group(vec![read]),
            ]),
            exp(1, 0, 0),
        ])
    };
    let mut cfile: Vec<(u32, [u32; 4])> = (2..8).map(|k| (k, [100 + k, 0, 0, 0])).collect();
    cfile.push((255, [7, 0, 0, 0]));
    let run_ar = |w: &[u32], a: u32, b: u32| {
        let mut cf = cfile.clone();
        cf.push((0, [a, b, 0, 0]));
        let inp = Inputs {
            cfile: cf,
            ..Inputs::default()
        };
        run(w, &kat_options(Stage::Vertex), &inp)[KAT_OUT as usize][0]
    };
    // GPR R[3 + AR.X] with INDEX_AR_Y still uses AR.X.
    let g = ar_src(r(3, 0), 1);
    assert_eq!(run_ar(&prog(MOVA_INT, g), 2, 0), 50);
    assert_eq!(run_ar(&prog(MOVA_INT, g), 1, 0), 40);
    // Constant c[2 + AR.Y] (INDEX_AR_Y).
    let k2 = ar_src(k(C0 + 2, 0), 1);
    assert_eq!(run_ar(&prog(MOVA_INT, k2), 0, 3), 105);
    // INDEX_AR_X on a constant uses AR.X.
    let k2x = ar_src(k(C0 + 2, 0), 0);
    assert_eq!(run_ar(&prog(MOVA_INT, k2x), 1, 3), 103);
    // MOVA_FLOOR(1.75) = 1, MOVA(1.5) = FLOOR(2.0) = 2, MOVA(1.25) = 1.
    assert_eq!(run_ar(&prog(MOVA_FLOOR, k2), 0, 0x3fe0_0000), 103);
    assert_eq!(run_ar(&prog(MOVA, k2), 0, 0x3fc0_0000), 104);
    assert_eq!(run_ar(&prog(MOVA, k2), 0, 0x3fa0_0000), 103);
    // MOVA(-0.5) = FLOOR(0.0) = 0.
    assert_eq!(run_ar(&prog(MOVA, k2), 0, 0xbf00_0000), 102);
    // Out of range: -256, so c[0 + AR.Y] is past the file and reads 0.
    let k0 = ar_src(k(C0, 0), 1);
    assert_eq!(run_ar(&prog(MOVA_INT, k0), 0, 255), 7);
    assert_eq!(run_ar(&prog(MOVA_INT, k0), 0, 256), 0);
    assert_eq!(run_ar(&prog(MOVA_FLOOR, k0), 0, 0x4380_0000), 0);
    assert_eq!(run_ar(&prog(MOVA_FLOOR, k0), 0, NAN), 0);
    // Destination R[0 + AR.X] (INDEX_AR_X) = R3.x: AR.X = 1 writes R1.x,
    // AR.X = 2 writes R2.x and leaves R1.x 0.
    let mut d = op2(MOV, 0, 0, r(3, 0), S::default());
    d.index_mode = 0;
    d.dst_rel = true;
    let w = assemble(&[
        Cf::Alu(vec![
            lit(3, 30),
            group(vec![op2(MOVA_INT, 0, 0, c(0), S::default()).nowrite()]),
            group(vec![d]),
        ]),
        exp(1, 0, 0),
    ]);
    assert_eq!(run_ar(&w, 1, 0), 30);
    assert_eq!(run_ar(&w, 2, 0), 0);
}

/// CALL inside a subroutine (§3.7.6): main calls A, A calls B; each adds
/// to R1, and RETURN goes back to the caller's next instruction. With
/// CALL_COUNT 32 for the inner call the depth would be 33 > 32, so it is
/// skipped.
#[test]
fn nested_call() {
    let prog = |inner_count: u32| {
        assemble_eop(
            &[
                Cf::Flow(F {
                    inst: CALL,
                    addr: 2,
                    call_count: 1,
                    ..F::default()
                }),
                exp(1, 0, 0),
                Cf::Alu(vec![group(vec![op2(ADD, 1, 0, r(1, 0), one_s())])]),
                Cf::Flow(F {
                    inst: CALL,
                    addr: 6,
                    call_count: inner_count,
                    ..F::default()
                }),
                Cf::Alu(vec![group(vec![op2(ADD, 1, 2, r(1, 2), one_s())])]),
                fl(RETURN, 0),
                Cf::Alu(vec![group(vec![op2(ADD, 1, 1, r(1, 1), one_s())])]),
                fl(RETURN, 0),
            ],
            1,
        )
    };
    let x = |w: &[u32]| {
        let o = run_vs(w, [0; 4], [0; 4], vec![]);
        [o[0][0], o[0][1], o[0][2]]
    };
    assert_eq!(x(&prog(1)), [ONE, ONE, ONE]);
    assert_eq!(x(&prog(32)), [ONE, 0, ONE]);
    let p = relift_gpu_r700::decode(&prog(1)).unwrap();
    assert_eq!(
        relift_gpu_r700::flow_path(&p),
        relift_gpu_r700::FlowPath::Structured
    );
}

/// The PRED_SET* written value is a predicate counter (§9.2: 0.0 where it
/// executes, 1.0 where it skips): PRED_SETGT then PRED_SET_INV on its dst
/// is an if / else, so exactly one of R1.x (then) and R1.y (else) is
/// written. With the opposite values (1.0 / 0.0) INV would skip both.
#[test]
fn pred_set_counter_else() {
    let w = assemble(&[
        Cf::Alu(vec![
            group(vec![op2(PRED_SETGT, 2, 0, c(0), c(1)).upd_pred()]),
            group(vec![op2(MOV, 1, 0, c1(0), S::default()).pred(true)]),
            group(vec![
                op2(PRED_SET_INV, 2, 0, r(2, 0), S::default()).upd_pred(),
            ]),
            group(vec![op2(MOV, 1, 1, c1(1), S::default()).pred(true)]),
        ]),
        exp(1, 0, 1),
    ]);
    let c1v = [A1, A2, 0, 0];
    let o = run_vs(&w, [TWO, ONE, 0, 0], c1v, vec![]);
    assert_eq!(o[0], [A1, 0, 0, 0]);
    assert_eq!(o[1][0], ONE, "INV of 0.0 (executed) is 1.0");
    let o = run_vs(&w, [ONE, TWO, 0, 0], c1v, vec![]);
    assert_eq!(o[0], [0, A2, 0, 0]);
    assert_eq!(o[1][0], 0, "INV of 1.0 (skipped) is 0.0");
}
