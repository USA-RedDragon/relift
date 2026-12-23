//! The instruction census of `census.tsv`, written by `RELIFT_BLESS=1 cargo test --test census`.
//!
//! An entry counts as lifted when some minimal program holding it translates
//! to SPIR-V without an error. `RELIFT_CENSUS_WHY=1` prints each entry that
//! does not, with the translator's last reason.

mod common;

use common::*;
use relift_gpu_r700::decode::{CfKind, Program, decode, decode_fetch_shader};
use relift_gpu_r700::isa::{self, AluOp};
use relift_gpu_r700::translate::{Stage, translate};
use std::panic::{AssertUnwindSafe, catch_unwind};

const NOP: u32 = 0;
const CALL_FS: u32 = 19;
const PUSH: u32 = 11;
const POP: u32 = 14;
const JUMP: u32 = 10;
const LOOP_END: u32 = 5;
const LOOP_START_NO_AL: u32 = 7;
const PUSH_BEFORE: u32 = 9;
const PRED_SETGT: u32 = 33;
const MOV: u32 = 25;

#[derive(Clone)]
struct Cand {
    words: Vec<u32>,
    fetch: Option<Vec<u32>>,
    stage: Stage,
}

type Present<'a> = &'a dyn Fn(&Program, Option<&Program>) -> bool;

fn export(stage: Stage, gpr: u32) -> Cf {
    let ty = if stage == Stage::Pixel { 0 } else { 2 };
    Cf::Exp {
        ty,
        base: 0,
        gpr,
        swizzle: XYZW,
        burst: 0,
    }
}

fn group(a: Vec<A>) -> (Vec<A>, Vec<u32>) {
    (a, vec![])
}

fn mov_clause() -> Cf {
    Cf::Alu(vec![group(vec![op2(MOV, 1, 0, k(C0, 0), S::default())])])
}

fn pred_clause() -> Cf {
    Cf::AluAs(
        PUSH_BEFORE,
        vec![group(vec![
            op2(PRED_SETGT, 2, 0, k(C0, 0), k(C0, 1))
                .upd_exec()
                .nowrite(),
        ])],
    )
}

fn plain_cands(stage: Stage, make: &dyn Fn(u32, u32) -> Cf) -> Vec<Cand> {
    let mut out = Vec::new();
    let e = |g| export(stage, g);
    for a in 0..9 {
        for pop in 0..3 {
            let x = || make(a, pop);
            let progs: Vec<Vec<u32>> = vec![
                assemble(&[mov_clause(), x(), e(1)]),
                assemble(&[
                    fl(PUSH, 0),
                    mov_clause(),
                    x(),
                    mov_clause(),
                    fl_pop(POP, 0, 1),
                    e(1),
                ]),
                assemble(&[pred_clause(), x(), mov_clause(), fl_pop(POP, 0, 1), e(1)]),
                assemble(&[
                    Cf::Flow(F {
                        inst: LOOP_START_NO_AL,
                        addr: 5,
                        cf_const: 1,
                        ..F::default()
                    }),
                    mov_clause(),
                    x(),
                    mov_clause(),
                    fl(LOOP_END, 1),
                    e(1),
                ]),
                assemble(&[
                    Cf::Flow(F {
                        inst: 4,
                        addr: 5,
                        cf_const: 1,
                        ..F::default()
                    }),
                    mov_clause(),
                    x(),
                    mov_clause(),
                    fl(LOOP_END, 1),
                    e(1),
                ]),
                assemble(&[pred_clause(), x(), mov_clause(), e(1)]),
                assemble(&[x(), mov_clause(), e(1)]),
                assemble(&[x(), e(1)]),
                assemble_eop(&[x(), e(1), fl(20, 0)], 1),
                assemble_eop(&[mov_clause(), x(), e(1), fl(20, 0)], 2),
            ];
            for words in progs {
                out.push(Cand {
                    words,
                    fetch: None,
                    stage,
                });
            }
        }
    }
    out
}

fn cf_cands(inst: u32) -> Vec<Cand> {
    let mut out = Vec::new();
    for stage in [Stage::Vertex, Stage::Pixel] {
        if (32..64).contains(&inst) {
            for (ty, base) in [(0, 0), (1, 60), (2, 0), (3, 0)] {
                {
                    let mut w = assemble(&[Cf::Plain(inst), export(stage, 1)]);
                    w[0] = base | ty << 13 | 1 << 15;
                    out.push(Cand {
                        words: w,
                        fetch: None,
                        stage,
                    });
                }
            }
            let exp = |ty, base| Cf::Exp {
                ty,
                base,
                gpr: 1,
                swizzle: XYZW,
                burst: 0,
            };
            let ty = if stage == Stage::Pixel { 0 } else { 2 };
            out.push(Cand {
                words: assemble(&[exp(ty, 0), exp(ty, 1)]),
                fetch: None,
                stage,
            });
            continue;
        }
        out.extend(plain_cands(stage, &|a, pop| {
            Cf::Flow(F {
                inst,
                addr: a,
                pop,
                cf_const: 1,
                ..F::default()
            })
        }));
    }
    out
}

fn fetch_shader(cf_inst: u32, fetch_words: [u32; 4]) -> Vec<u32> {
    let mut w = vec![0u32; 16];
    w[0] = 4;
    w[1] = cf_inst << 23;
    w[3] = 20 << 23 | 1 << 31;
    w[8..12].copy_from_slice(&fetch_words);
    w
}

fn vtx_words(inst: u32) -> [u32; 4] {
    let loc = if inst == 1 { 0 } else { 1 };
    [
        inst | 160 << 8 | 15 << 26,
        loc | XYZW_MASK_BITS | 35 << 22 | 2 << 28,
        2 << 16 | 1 << 19,
        0,
    ]
}

const XYZW_MASK_BITS: u32 = 1 << 12 | 2 << 15 | 3 << 18;

fn tex_words(inst: u32) -> [u32; 4] {
    [inst, 1 | 1 << 12 | 2 << 15 | 3 << 18, 0, 0]
}

fn fetch_cands(cf_inst: u32, words: [u32; 4]) -> Vec<Cand> {
    let mut out = Vec::new();
    let main = assemble(&[Cf::Plain(CALL_FS), export(Stage::Vertex, 1)]);
    out.push(Cand {
        words: main,
        fetch: Some(fetch_shader(cf_inst, words)),
        stage: Stage::Vertex,
    });
    let mut w = vec![0u32; 12];
    w[0] = 4;
    w[1] = cf_inst << 23 | 1 << 31;
    w[2] = 0;
    w[3] = 1 << 21 | NOP << 23 | 1 << 31;
    w[4..8].copy_from_slice(&[0; 4]);
    w[8..12].copy_from_slice(&words);
    out.push(Cand {
        words: w,
        fetch: None,
        stage: Stage::Vertex,
    });
    out
}

fn alu_clause_cf(inst: u32, g: Vec<A>) -> Cf {
    Cf::AluAs(inst, vec![group(g)])
}

fn alu_cands(op: &AluOp, op3: bool, code: u32) -> Vec<Cand> {
    let mut out = Vec::new();
    let reduction = op.unit == isa::Unit::Reduction;
    let elems: Vec<u32> = if reduction { vec![0] } else { vec![0, 1, 2, 3] };
    let srcs: [[S; 3]; 2] = [
        [k(C0, 0), k(C0 + 1, 1), k(C0 + 2, 2)],
        [r(0, 0), r(0, 1), r(0, 2)],
    ];
    for stage in [Stage::Vertex, Stage::Pixel] {
        let e = |g| export(stage, g);
        for e0 in &elems {
            for s in &srcs {
                for variant in 0..4 {
                    let slots: Vec<A> = (0..if reduction { 4 } else { 1 })
                        .map(|j| {
                            let el = if reduction { j } else { *e0 };
                            let a = if op3 {
                                op3_slot(code, 1, el, s[0], s[1], s[2])
                            } else {
                                op2(code, 1, el, s[0], s[1])
                            };
                            match variant {
                                1 => a.upd_pred(),
                                2 => a.upd_exec().nowrite(),
                                3 => a.nowrite(),
                                _ => a,
                            }
                        })
                        .collect();
                    let flat = assemble(&[alu_clause_cf(8, slots.clone()), e(1)]);
                    let in_if = assemble(&[
                        pred_clause(),
                        fl(JUMP, 3),
                        alu_clause_cf(8, slots.clone()),
                        fl_pop(POP, 0, 1),
                        e(1),
                    ]);
                    let pushed = assemble(&[
                        alu_clause_cf(PUSH_BEFORE, slots),
                        fl(JUMP, 3),
                        mov_clause(),
                        fl_pop(POP, 0, 1),
                        e(1),
                    ]);
                    for words in [flat, in_if, pushed] {
                        out.push(Cand {
                            words,
                            fetch: None,
                            stage,
                        });
                    }
                }
            }
        }
    }
    out
}

fn op3_slot(code: u32, dst: u32, elem: u32, a: S, b: S, c: S) -> A {
    op3(code, dst, elem, a, b, c)
}

fn alu_clause_cands(inst: u32) -> Vec<Cand> {
    let mut out = Vec::new();
    for stage in [Stage::Vertex, Stage::Pixel] {
        out.extend(plain_cands(stage, &|_, _| {
            let g = vec![
                op2(PRED_SETGT, 2, 0, k(C0, 0), k(C0, 1))
                    .upd_exec()
                    .nowrite(),
            ];
            alu_clause_cf(inst, g)
        }));
        out.extend(plain_cands(stage, &|_, _| {
            alu_clause_cf(inst, vec![op2(MOV, 1, 0, k(C0, 0), S::default())])
        }));
    }
    out
}

fn eval(cands: &[Cand], present: Present) -> Result<(), String> {
    let mut why = String::from("no program of the entry decodes");
    for c in cands {
        let Ok(p) = decode(&c.words) else {
            continue;
        };
        let fs = match &c.fetch {
            Some(f) => match decode_fetch_shader(f) {
                Ok(p) => Some(p),
                Err(_) => continue,
            },
            None => None,
        };
        if !present(&p, fs.as_ref()) {
            continue;
        }
        let mut o = kat_options(c.stage);
        o.vtx_semantics = vec![0];
        o.fetch = fs;
        match catch_unwind(AssertUnwindSafe(|| translate(&p, &o))) {
            Ok(Ok(_)) => return Ok(()),
            Ok(Err(e)) => why = e.0,
            Err(_) => why = "the translator panicked".into(),
        }
    }
    Err(why)
}

fn cf_has(name: &'static str) -> impl Fn(&Program, Option<&Program>) -> bool {
    move |p, f| {
        p.cf.iter()
            .chain(f.map(|f| f.cf.iter()).into_iter().flatten())
            .any(|c| c.name() == name)
    }
}

fn alu_has(name: &'static str, op3: bool) -> impl Fn(&Program, Option<&Program>) -> bool {
    move |p, _| {
        p.cf.iter().any(|c| match &c.kind {
            CfKind::Alu { clause, .. } => clause.groups.iter().any(|g| {
                g.insts
                    .iter()
                    .any(|(_, i)| i.op.name == name && i.op3 == op3)
            }),
            _ => false,
        })
    }
}

fn fetch_has(inst: u32, tex: bool) -> impl Fn(&Program, Option<&Program>) -> bool {
    use relift_gpu_r700::decode::Fetch;
    move |p, f| {
        p.cf.iter()
            .chain(f.map(|f| f.cf.iter()).into_iter().flatten())
            .any(|c| match &c.kind {
                CfKind::Fetch { fetches, .. } => fetches.iter().any(|x| match x {
                    Fetch::Vtx { f, .. } => !tex && f.inst == inst,
                    Fetch::Tex { f, .. } => tex && f.inst == inst,
                }),
                _ => false,
            })
    }
}

#[test]
fn the_census_is_current() {
    let why = std::env::var_os("RELIFT_CENSUS_WHY").is_some();
    let (mut have, mut total) = (0usize, 0usize);
    let mut tally = |table: &str, name: &str, r: Result<(), String>| {
        total += 1;
        match r {
            Ok(()) => have += 1,
            Err(e) if why => eprintln!("{table} {name}: {e}"),
            Err(_) => {}
        }
    };
    for (i, n) in isa::CF_INST.iter().enumerate() {
        let Some(n) = n else { continue };
        let i = i as u32;
        let mut cands = cf_cands(i);
        if matches!(i, 1..=3) {
            cands = fetch_cands(i, vtx_words(1));
            cands.extend(fetch_cands(i, vtx_words(0)));
            cands.extend(cf_cands(i));
        }
        if i == CALL_FS {
            cands.extend(fetch_cands(3, vtx_words(1)));
        }
        tally("CF_INST", n, eval(&cands, &cf_has(n)));
    }
    for (i, n) in isa::CF_ALU_INST.iter().enumerate() {
        let Some(n) = n else { continue };
        tally(
            "CF_ALU_INST",
            n,
            eval(&alu_clause_cands(i as u32), &cf_has(n)),
        );
    }
    for (i, o) in isa::OP2.iter().enumerate() {
        let Some(o) = o else { continue };
        tally(
            "OP2",
            o.name,
            eval(&alu_cands(o, false, i as u32), &alu_has(o.name, false)),
        );
    }
    for (i, o) in isa::OP3.iter().enumerate() {
        let Some(o) = o else { continue };
        tally(
            "OP3",
            o.name,
            eval(&alu_cands(o, true, i as u32), &alu_has(o.name, true)),
        );
    }
    for (i, n) in isa::VTX_INST.iter().enumerate() {
        let Some(n) = n else { continue };
        let i = i as u32;
        let mut cands = fetch_cands(3, vtx_words(i));
        cands.extend(fetch_cands(2, vtx_words(i)));
        tally("VTX_INST", n, eval(&cands, &fetch_has(i, false)));
    }
    for (i, n) in isa::TEX_INST.iter().enumerate() {
        let Some(n) = n else { continue };
        let i = i as u32;
        let cands = fetch_cands(1, tex_words(i));
        tally("TEX_INST", n, eval(&cands, &fetch_has(i, true)));
    }
    check(
        vec![("r700".to_string(), have, total)],
        "R700 shader instructions of AMD's R700-Family ISA tables (CF, CF ALU, OP2, OP3, vertex and texture fetch), and how many the translator lifts",
    );
}

fn check(rows: Vec<(String, usize, usize)>, title: &str) {
    let mut out = format!("# title: {title}\n# profile\tlifting\tdefined\n");
    for (name, have, total) in rows {
        out.push_str(&format!("{name}\t{have}\t{total}\n"));
    }
    let path = concat!(env!("CARGO_MANIFEST_DIR"), "/census.tsv");
    if std::env::var_os("RELIFT_BLESS").is_some() {
        relift_cache::write_if_changed(std::path::Path::new(path), out.as_bytes()).unwrap();
    }
    assert_eq!(std::fs::read_to_string(path).unwrap_or_default(), out);
}
