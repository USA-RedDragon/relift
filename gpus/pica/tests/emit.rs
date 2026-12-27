//! Known-answer tests of geometry shader emission (3dbrew "Shader
//! Instruction Set": SETEMIT sets the vertex id, the primitive flag and
//! the winding flag of the next EMIT; the four-vertex buffer is not
//! cleared when a primitive is emitted), in the KAT form on the SPIR-V
//! interpreter, and of the geometry form's gather table and output.

mod common;

use common::*;
use relift_gpu_pica::cmd::emit_bound;
use relift_gpu_pica::shbin::{Output, Semantic, Stage};
use relift_gpu_pica::translate::{
    self, Form, IN_BINDING, OUT_BINDING, Options, RECORD_WORDS, UNIFORM_BINDING, UNIFORM_LEN,
};
use relift_gpu_spvi::{Denorm, Env, Memory, Module, Run};
use std::collections::HashMap;

fn f(x: f32) -> u32 {
    x.to_bits()
}

/// `mov o0, c<n>` then SETEMIT and EMIT.
fn put(a: &mut Asm, n: u32, vtx: u32, prim: bool, inv: bool) {
    a.f1u(MOV, o(0), "xyzw", c(n))
        .setemit(vtx, prim, inv)
        .plain(EMIT);
}

/// c0..c7 = (k, 0, 0, 1) for vertex k.
fn vertices() -> Inputs {
    Inputs {
        c: (0..8).map(|k| (k, [f(k as f32), 0, 0, ONE])).collect(),
        ..Inputs::default()
    }
}

fn ids(out: &Out) -> Vec<[f32; 3]> {
    out.tris
        .iter()
        .map(|t| t.map(|v| f32::from_bits(v[0])))
        .collect()
}

#[test]
fn one_vertex_makes_no_primitive() {
    let mut a = Asm::default();
    put(&mut a, 3, 0, false, false);
    a.plain(END);
    let out = run(&a, &vertices());
    assert_eq!(out.ended, 1);
    assert_eq!(out.prims, 0);
    assert_eq!(out.o[0], [f(3.0), 0, 0, ONE]);
}

#[test]
fn three_vertices_make_a_triangle_in_slot_order() {
    let mut a = Asm::default();
    put(&mut a, 5, 1, false, false);
    put(&mut a, 6, 2, false, false);
    put(&mut a, 4, 0, true, false);
    a.plain(END);
    let out = run(&a, &vertices());
    assert_eq!(out.prims, 1);
    assert_eq!(ids(&out), [[4.0, 5.0, 6.0]]);
}

#[test]
fn the_winding_flag_swaps_slots_one_and_two() {
    let mut a = Asm::default();
    put(&mut a, 1, 0, false, false);
    put(&mut a, 2, 1, false, false);
    put(&mut a, 3, 2, true, true);
    a.plain(END);
    assert_eq!(ids(&run(&a, &vertices())), [[1.0, 3.0, 2.0]]);
}

#[test]
fn six_vertices_reuse_the_buffer_as_a_strip() {
    let mut a = Asm::default();
    put(&mut a, 0, 0, false, false);
    put(&mut a, 1, 1, false, false);
    put(&mut a, 2, 2, true, false);
    put(&mut a, 3, 0, true, true);
    put(&mut a, 4, 1, true, false);
    put(&mut a, 5, 2, true, true);
    a.plain(END);
    let out = run(&a, &vertices());
    assert_eq!(out.prims, 4);
    assert_eq!(
        ids(&out),
        [
            [0.0, 1.0, 2.0],
            [3.0, 2.0, 1.0],
            [3.0, 4.0, 2.0],
            [3.0, 5.0, 4.0]
        ]
    );
}

#[test]
fn a_new_primitive_restarts_from_the_kept_slots() {
    let mut a = Asm::default();
    put(&mut a, 0, 0, false, false);
    put(&mut a, 1, 1, false, false);
    put(&mut a, 2, 2, true, false);
    put(&mut a, 7, 2, true, false);
    a.plain(END);
    assert_eq!(
        ids(&run(&a, &vertices())),
        [[0.0, 1.0, 2.0], [0.0, 1.0, 7.0]]
    );
}

#[test]
fn emission_in_a_called_procedure_and_a_loop() {
    let mut a = Asm::default();
    a.f3(LOOP, 0, 2, 0);
    let call_at = a.pc();
    a.f2(CALL, X, 0, 0);
    a.plain(NOP).plain(END);
    let proc_at = a.pc();
    a.f1u(MOV, o(0), "xyzw", c(1).idx(3))
        .setemit(0, false, false)
        .plain(EMIT)
        .setemit(1, false, false)
        .plain(EMIT)
        .setemit(2, true, false)
        .plain(EMIT);
    let n = a.pc() - proc_at;
    a.patch(call_at, proc_at, n);
    let mut i = vertices();
    i.i = vec![(0, [2, 0, 1, 0])];
    let out = run(&a, &i);
    assert_eq!(out.ended, 1);
    assert_eq!(out.prims, 3);
    assert_eq!(
        ids(&out),
        [[1.0, 1.0, 1.0], [2.0, 2.0, 2.0], [3.0, 3.0, 3.0]]
    );
}

#[test]
fn every_primitive_counts_past_the_stored_ones() {
    let mut a = Asm::default();
    for _ in 0..12 {
        put(&mut a, 1, 0, true, false);
    }
    a.plain(END);
    let out = run(&a, &vertices());
    assert_eq!(out.prims, 12);
    assert_eq!(out.tris.len(), translate::KAT_EMIT_CAP as usize);
}

#[test]
fn the_emit_bound_follows_every_path() {
    let mut a = Asm::default();
    put(&mut a, 0, 0, true, false);
    a.f2(IFC, X, 0, 0);
    let if_at = a.pc() - 1;
    put(&mut a, 0, 0, true, false);
    put(&mut a, 0, 0, true, false);
    let else_at = a.pc();
    put(&mut a, 0, 0, true, false);
    let end_at = a.pc();
    a.patch(if_at, else_at, end_at - else_at);
    a.plain(END);
    assert_eq!(emit_bound(&a.program(), 0), Some(3));
    let mut l = Asm::default();
    let top = l.pc();
    put(&mut l, 0, 0, true, false);
    l.f2(JMPC, X, top, 0).plain(END);
    assert_eq!(emit_bound(&l.program(), 0), None);
}

fn pos(reg: u16) -> Output {
    Output {
        semantic: Semantic::Position,
        reg,
        mask: 0xf,
    }
}

#[test]
fn the_geometry_form_reads_its_gather_table_and_writes_triangles() {
    let mut a = Asm::default();
    a.f1(ADD, o(2), "xyzw", c(20), v(0))
        .setemit(0, false, false)
        .plain(EMIT)
        .f1(ADD, o(2), "xyzw", c(20), v(1))
        .setemit(1, false, false)
        .plain(EMIT)
        .f1u(MOV, o(2), "xyzw", c(1))
        .setemit(2, true, true)
        .plain(EMIT)
        .plain(END);
    let mut records = vec![[[0u32; 4]; 16]; 3];
    for (k, r) in records.iter_mut().enumerate() {
        r[5] = [f(k as f32 + 1.0), f(10.0), 0, ONE];
    }
    let gather = [
        2,
        translate::PLACED_PASS,
        7,
        12,
        0,
        1,
        2,
        2,
        0,
        5,
        1,
        37,
        2,
        17,
        1 << 31 | 7,
        0,
        21,
    ];
    let (w, _) = run_geometry(
        &a.program(),
        0,
        &[pos(2)],
        &[(20, [f(100.0), 0, 0, 0])],
        &records,
        &gather,
    );
    let vtx = |n: usize| -> [f32; 4] {
        std::array::from_fn(|c| f32::from_bits(w[n * RECORD_WORDS as usize + 8 + c]))
    };
    assert_eq!(vtx(0), [101.0, 10.0, 0.0, 1.0]);
    assert_eq!(vtx(1), [0.0, 0.0, 0.0, 0.0]);
    assert_eq!(vtx(2), [103.0, 10.0, 0.0, 1.0]);
    assert_eq!(vtx(3), [102.0, 10.0, 0.0, 1.0]);
    assert_eq!(vtx(4), [7.0, 7.0, 7.0, 7.0]);
    assert_eq!(vtx(5), [100.0, 0.0, 0.0, 0.0]);
}

/// `r0 = 0; do { o0 = r0; emit a triangle; r0 += 1 } while r0 < c0`: as
/// many triangles as `c0` says, a count no walk of the program can bound.
fn emit_c0_triangles() -> Asm {
    let mut a = Asm::default();
    a.f1u(MOV, rd(0), "xyzw", c(21));
    let top = a.pc();
    a.f1u(MOV, o(0), "xyzw", r(0))
        .setemit(0, true, false)
        .plain(EMIT)
        .f1(ADD, rd(0), "xyzw", c(20), r(0))
        .cmp(c(0), 4, 4, r(0))
        .f2(JMPC, X, top, 0)
        .plain(END);
    a
}

#[test]
fn a_geometry_count_without_end_is_not_a_partial_success() {
    let mut a = Asm::default();
    a.setemit(0, true, false)
        .plain(EMIT)
        .plain(BREAK)
        .plain(END);
    let gather = [1, translate::COUNT_PASS, 5, 0, 0, 0];
    let (_, counted) = run_geometry(&a.program(), 0, &[pos(0)], &[], &[[[0; 4]; 16]], &gather);
    assert_eq!(counted[3], u32::MAX, "aborted after one primitive");
}

#[test]
fn a_counting_pass_then_a_placed_pass_keep_every_triangle() {
    let a = emit_c0_triangles();
    assert_eq!(emit_bound(&a.program(), 0), None);
    let uniforms = [(20, [f(1.0); 4])];
    let gather = [
        2,
        translate::COUNT_PASS,
        7,
        10,
        0,
        0,
        0,
        1,
        16,
        1 << 31 | 3,
        1,
        16,
        1 << 31 | 40,
    ];
    let (w, counted) = run_geometry(
        &a.program(),
        0,
        &[pos(0)],
        &uniforms,
        &[[[0; 4]; 16]],
        &gather,
    );
    assert_eq!(counted[4..6], [3, 40], "each invocation's primitive count");
    assert!(
        w.iter().all(|&x| x == 0),
        "a counting pass writes no triangle"
    );
    let mut placed = counted.clone();
    placed[1] = translate::PLACED_PASS;
    placed[4..7].copy_from_slice(&[0, 3, 43]);
    let (w, _) = run_geometry(
        &a.program(),
        0,
        &[pos(0)],
        &uniforms,
        &[[[0; 4]; 16]],
        &placed,
    );
    assert_eq!(w.len(), 43 * 3 * RECORD_WORDS as usize);
    let first: Vec<f32> = (0..43)
        .map(|t| f32::from_bits(w[3 * t * RECORD_WORDS as usize]))
        .collect();
    let want: Vec<f32> = (0..3).chain(0..40).map(|k| k as f32).collect();
    assert_eq!(
        first, want,
        "invocation 0's 3 triangles, then invocation 1's 40"
    );
    let mut window = placed.clone();
    window[4..7].copy_from_slice(&[10u32.wrapping_neg(), 3u32.wrapping_sub(10), 20]);
    let (w, _) = run_geometry(
        &a.program(),
        0,
        &[pos(0)],
        &uniforms,
        &[[[0; 4]; 16]],
        &window,
    );
    let first: Vec<f32> = (0..20)
        .map(|t| f32::from_bits(w[3 * t * RECORD_WORDS as usize]))
        .collect();
    let want: Vec<f32> = (7..27).map(|k| k as f32).collect();
    assert_eq!(
        first, want,
        "a window of 20 from triangle 10: invocation 1's 7th on"
    );
}

#[test]
fn the_vertex_compute_form_writes_one_record_per_vertex() {
    let mut a = Asm::default();
    a.f1(ADD, o(3), "xyzw", v(0), v(0)).plain(END);
    let o = Options {
        form: Form::VertexCompute,
        stage: Stage::Vertex,
        main: 0,
        outputs: Vec::new(),
        input_mask: 0,
        max_steps: 64,
    };
    let spv = translate::translate(&a.program(), &o).expect("translate");
    spirv_val(&spv);
    let m = Module::parse(&spv);
    let mut verts = vec![0u32; 2 * 64];
    verts[0..4].copy_from_slice(&[f(1.0), f(2.0), 0, ONE]);
    verts[64..68].copy_from_slice(&[f(-3.0), 0, 0, ONE]);
    let mut out = words(&vec![0u32; 2 * RECORD_WORDS as usize]);
    for i in 0..2 {
        let env = Env {
            denorm: Denorm::Preserve,
            canonical_nan: false,
            mul_zero_positive: false,
            uniforms: HashMap::from([
                ((0, UNIFORM_BINDING), UNI),
                ((0, IN_BINDING), INB),
                ((0, OUT_BINDING), OUTB),
            ]),
            arrays: HashMap::new(),
            io: HashMap::new(),
            images: HashMap::new(),
            log_stores: false,
            local_id: [0; 3],
            group_id: [i, 0, 0],
            local_index: 0,
            subgroup_size: 1,
            fold_identity: false,
        };
        let mut run = Run::new(
            &m,
            &env,
            Memory {
                regions: vec![
                    (UNI, words(&vec![0u32; 4 * UNIFORM_LEN as usize])),
                    (INB, words(&verts)),
                    (OUTB, out.clone()),
                ],
            },
        );
        run.main();
        out = (0..out.len() as u64)
            .map(|k| run.mem.read(OUTB + k, 1) as u8)
            .collect();
    }
    let w: Vec<u32> = out
        .as_chunks::<4>()
        .0
        .iter()
        .map(|b| u32::from_le_bytes(*b))
        .collect();
    assert_eq!(w[12..16], [f(2.0), f(4.0), 0, TWO]);
    assert_eq!(w[64 + 12..64 + 16], [f(-6.0), 0, 0, TWO]);
}
