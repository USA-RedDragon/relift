//! Flow control in the KAT form: IF/ELSE, loops with BREAK, calls, jumps
//! and the stack rules of 3dbrew's "Control Flow" section.

mod common;

use common::*;

fn k(n: f32) -> [u32; 4] {
    [fb(n); 4]
}

fn consts(xs: &[f32]) -> Inputs {
    Inputs {
        c: xs
            .iter()
            .enumerate()
            .map(|(i, &x)| (i as u32, k(x)))
            .collect(),
        ..Inputs::default()
    }
}

#[test]
fn ifc_else() {
    let mut p = Asm::default();
    p.f1u(MOV, rd(1), "xyzw", c(1))
        .cmp(c(0), 0, 0, r(1))
        .f2(IFC, X, 4, 1)
        .f1u(MOV, rd(0), "xyzw", c(2))
        .f1u(MOV, rd(0), "xyzw", c(3))
        .f1u(MOV, rd(2), "xyzw", c(2))
        .plain(END);
    let outs = run_batch(
        &p,
        &[consts(&[1.0, 1.0, 5.0, 7.0]), consts(&[1.0, 2.0, 5.0, 7.0])],
    );
    assert_eq!(outs[0].r[0], k(5.0));
    assert_eq!(outs[1].r[0], k(7.0));
    for o in &outs {
        assert_eq!(o.r[2], k(5.0));
        assert_eq!(o.ended, 1);
    }
}

#[test]
fn ifu_by_bool_uniform() {
    let mut p = Asm::default();
    p.f3(IFU, 3, 2, 0).f1u(MOV, rd(0), "xyzw", c(0)).plain(END);
    let mut on = consts(&[3.0]);
    on.b = 1 << 3;
    let outs = run_batch(&p, &[consts(&[3.0]), on]);
    assert_eq!(outs[0].r[0], [0; 4]);
    assert_eq!(outs[1].r[0], k(3.0));
}

#[test]
fn nested_ifs() {
    let mut p = Asm::default();
    p.f1u(MOV, rd(1), "xyzw", c(1))
        .cmp(c(0), 0, 2, r(1))
        .f2(IFC, X, 6, 0)
        .f2(IFC, Y, 5, 1)
        .f1u(MOV, rd(0), "x", c(2))
        .f1u(MOV, rd(0), "y", c(2))
        .f1u(MOV, rd(0), "z", c(2))
        .plain(END);
    let outs = run_batch(
        &p,
        &[
            consts(&[1.0, 1.0, 9.0]),
            consts(&[1.0, 2.0, 9.0]),
            consts(&[2.0, 1.0, 9.0]),
        ],
    );
    assert_eq!(outs[0].r[0], [0, fb(9.0), fb(9.0), 0]);
    assert_eq!(outs[1].r[0], [0, 0, fb(9.0), 0]);
    assert_eq!(outs[2].r[0], [0, 0, fb(9.0), 0]);
}

#[test]
fn loop_counts_and_al() {
    let mut p = Asm::default();
    p.f3(LOOP, 2, 1, 0)
        .f1(ADD, rd(0), "xyzw", c(0), r(0))
        .plain(END);
    let mut inp = consts(&[1.0]);
    inp.i.push((2, [4, 7, 2, 0]));
    let out = run(&p, &inp);
    assert_eq!(out.r[0], k(5.0));
    assert_eq!(out.al, 7 + 5 * 2);
}

#[test]
fn breakc_leaves_the_loop() {
    let mut p = Asm::default();
    p.f3(LOOP, 0, 3, 0)
        .f1(ADD, rd(0), "xyzw", c(0), r(0))
        .cmp(c(1), 3, 3, r(0))
        .f2(BREAKC, X, 0, 0)
        .f1u(MOV, rd(1), "xyzw", r(0))
        .plain(END);
    let mut inp = consts(&[1.0, 3.0]);
    inp.i.push((0, [9, 0, 1, 0]));
    let out = run(&p, &inp);
    assert_eq!(out.r[0], k(3.0));
    assert_eq!(out.r[1], k(3.0));
    assert_eq!(out.ended, 1);
}

#[test]
fn break_on_an_empty_loop_stack_stops() {
    let mut p = Asm::default();
    p.plain(BREAK).f1u(MOV, rd(0), "xyzw", c(0)).plain(END);
    let out = run(&p, &consts(&[1.0]));
    assert_eq!(out.ended, 3);
    assert_eq!(out.r[0], [0; 4]);
}

#[test]
fn running_off_the_end() {
    let mut p = Asm::default();
    p.f1u(MOV, rd(0), "xyzw", c(0));
    let out = run(&p, &consts(&[1.0]));
    assert_eq!(out.ended, 2);
    assert_eq!(out.r[0], k(1.0));
}

#[test]
fn call_returns() {
    let mut p = Asm::default();
    p.f2(CALL, X, 3, 2)
        .f1u(MOV, rd(1), "xyzw", r(0))
        .plain(END)
        .f1(ADD, rd(0), "xyzw", c(0), r(0))
        .f1(ADD, rd(0), "xyzw", c(0), r(0));
    let out = run(&p, &consts(&[1.0]));
    assert_eq!(out.r[1], k(2.0));
    assert_eq!(out.ended, 1);
}

#[test]
fn nested_calls() {
    let mut p = Asm::default();
    p.f2(CALL, X, 3, 2)
        .f2(CALL, X, 3, 2)
        .plain(END)
        .f2(CALL, X, 5, 1)
        .f1(MUL, rd(0), "xyzw", c(1), r(0))
        .f1(ADD, rd(0), "xyzw", c(0), r(0));
    let out = run(&p, &consts(&[1.0, 2.0]));
    assert_eq!(out.r[0], k(6.0));
}

#[test]
fn conditional_calls_and_jumps() {
    let mut p = Asm::default();
    p.f1u(MOV, rd(1), "xyzw", c(1))
        .cmp(c(0), 0, 1, r(1))
        .f2(CALLC, X, 10, 1)
        .f2(CALLC, Y, 11, 1)
        .f3(CALLU, 1, 11, 1)
        .f2(JMPC, NX, 7, 0)
        .f1u(MOV, rd(2), "xyzw", c(0))
        .f3(JMPU, 2, 9, 1)
        .f1u(MOV, rd(3), "xyzw", c(0))
        .plain(END)
        .f1(ADD, rd(0), "x", c(0), r(0))
        .f1(ADD, rd(0), "y", c(0), r(0));
    let mut a = consts(&[1.0, 1.0]);
    a.b = 1 << 1;
    let mut b = consts(&[1.0, 2.0]);
    b.b = 1 << 2;
    let outs = run_batch(&p, &[a, b]);
    assert_eq!(outs[0].r[0], [ONE, ONE, 0, 0]);
    assert_eq!(outs[0].r[2], k(1.0));
    assert_eq!(outs[0].r[3], [0; 4]);
    assert_eq!(outs[1].r[0], [0, ONE, 0, 0]);
    assert_eq!(outs[1].r[2], [0; 4]);
    assert_eq!(outs[1].r[3], k(1.0));
}

#[test]
fn jmpu_inverted() {
    let mut p = Asm::default();
    p.f3(JMPU, 0, 2, 1).f1u(MOV, rd(0), "xyzw", c(0)).plain(END);
    let mut set = consts(&[4.0]);
    set.b = 1;
    let outs = run_batch(&p, &[consts(&[4.0]), set]);
    assert_eq!(outs[0].r[0], [0; 4]);
    assert_eq!(outs[1].r[0], k(4.0));
}

#[test]
fn if_inside_a_loop() {
    let mut p = Asm::default();
    p.f1u(MOV, rd(1), "xyzw", c(1))
        .cmp(c(0), 0, 0, r(1))
        .f3(LOOP, 0, 6, 0)
        .f2(IFC, X, 5, 1)
        .f1(ADD, rd(0), "xyzw", c(0), r(0))
        .f1(ADD, rd(2), "xyzw", c(0), r(2))
        .plain(NOP)
        .plain(END);
    let mut a = consts(&[1.0, 1.0]);
    a.i.push((0, [2, 0, 1, 0]));
    let mut b = consts(&[1.0, 2.0]);
    b.i.push((0, [2, 0, 1, 0]));
    let outs = run_batch(&p, &[a, b]);
    assert_eq!(outs[0].r[0], k(3.0));
    assert_eq!(outs[0].r[2], [0; 4]);
    assert_eq!(outs[1].r[0], [0; 4]);
    assert_eq!(outs[1].r[2], k(3.0));
}

#[test]
/// A CALL that is the last word of a called block: the CALL stack pops
/// at the same step and wins over the jump (3dbrew "Control Flow").
fn call_at_block_end_is_dropped() {
    let mut p = Asm::default();
    p.f2(CALL, X, 3, 1).f1u(MOV, rd(1), "xyzw", c(0)).plain(END);
    for _ in 0..5 {
        let at = p.pc();
        p.f2(CALL, X, at + 2, 1).f1(ADD, rd(0), "xyzw", c(0), r(0));
    }
    p.f1(ADD, rd(2), "xyzw", c(0), r(2));
    let out = run(&p, &consts(&[1.0]));
    assert_eq!(out.r[1], k(1.0));
    assert_eq!(out.r[0], [0; 4]);
    assert_eq!(out.ended, 1);
}

#[test]
fn call_stack_overflow_drops_the_oldest() {
    let mut p = Asm::default();
    p.f2(CALL, X, 3, 2).f1u(MOV, rd(1), "xyzw", c(0)).plain(END);
    for _ in 0..5 {
        let at = p.pc();
        p.f2(CALL, X, at + 2, 2).f1(ADD, rd(0), "xyzw", c(0), r(0));
    }
    p.f1(ADD, rd(2), "xyzw", c(0), r(2)).plain(NOP);
    let out = run(&p, &consts(&[1.0]));
    assert_eq!(out.r[2], k(5.0));
    assert_eq!(out.r[1], [0; 4]);
    assert_eq!(out.ended, 2);
}
