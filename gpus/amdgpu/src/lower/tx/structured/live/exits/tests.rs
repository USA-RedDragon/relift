use super::*;
use crate::Isa;
use crate::lower::{Options, Stage};

const SAVE: u32 = 0xbe9e_047e;
const WQM: u32 = 0xbefe_0a7e;
const RESTORE: u32 = 0xbefe_041e;
const TEST: u32 = 0x7c02_00f2;
const REDUCE: u32 = 0x8a9e_6a1e;
const RESTRICT: u32 = 0xbe86_246a;
const RELEASE: u32 = 0xbefe_0406;
const SET: u32 = 0x7e08_02f2;
const CLEAR: u32 = 0x7e08_0280;
const PASS: u32 = 0x7e0a_0300;
const TAIL: [u32; 6] = [
    0xf800_180f,
    0x0404_0500,
    0xbf81_0000,
    0xf800_1890,
    0,
    0xbf81_0000,
];

fn graph(words: &[u32]) -> Graph {
    Graph::decode(Isa::Ps5, words).unwrap()
}

fn sample(name: &str) -> Vec<u32> {
    let mut p = vec![SAVE, WQM, SET];
    match name {
        "past" => p.extend([0xbf06_8081, 0xbf84_0003]),
        "execz" | "vccz" | "vccnz" => {
            let (init, branch, body) = match name {
                "execz" => (CLEAR, 0xbf88_0001, SET),
                "vccz" => (CLEAR, 0xbf86_0001, SET),
                _ => (SET, 0xbf87_0001, CLEAR),
            };
            p.extend([init, 0x7c08_00f2, RESTRICT, branch, body, RELEASE]);
        }
        "reduce" | "restore" => (),
        _ => unreachable!(),
    }
    p.extend([TEST, REDUCE]);
    if name == "restore" {
        p.extend([PASS, RESTORE, 0xbf88_0003]);
    } else {
        p.extend([0xbf84_0005, PASS, RESTORE]);
    }
    p.extend(TAIL);
    p
}

#[test]
fn saved_coverage_survives_uniform_bypass_and_empty_votes() {
    for name in ["reduce", "restore", "past", "execz", "vccz", "vccnz"] {
        let words = sample(name);
        let g = graph(&words);
        let proof = Exits::prove(&g, WaveSize::Wave64).unwrap_or_else(|e| panic!("{name}: {e}"));
        let export = g.nodes.iter().position(|n| n.inst.name() == "EXP").unwrap();
        assert!(proof.kill_before(export), "{name}: no retirement");
        assert!(!proof.kill_before(export - 1));
        capture(name, &g, &proof);
    }
}

fn reject(words: &[u32], why: &str) {
    let g = graph(words);
    match Exits::prove(&g, WaveSize::Wave64) {
        Err(e) => assert!(e.to_string().contains(why), "{e}: expected {why}"),
        Ok(_) => panic!("accepted {why}"),
    }
}

#[test]
fn vote_requires_a_witness_and_an_invisible_body() {
    let mut p = sample("vccz");
    p[5] = 0xbf80_0000;
    reject(&p, "wave vote");
    for effect in [0xbe88_0380, 0xbf8c_0000, TEST, 0xbf84_0001] {
        let mut p = sample("execz");
        p[7] = effect;
        reject(&p, "skip effect");
    }
    let mut p = sample("vccnz");
    p.splice(5..5, [0xbf06_8081, 0xbf84_0001]);
    reject(&p, "vote entry");
}

#[test]
fn exit_requires_coverage_and_the_actual_quiet_target() {
    let mut p = sample("reduce");
    p[5] = 0xbf85_0005;
    reject(&p, "exit condition");
    p[5] = 0xbf84_0005;
    p[11] = 0xf800_1800;
    reject(&p, "quiet target");
    p.insert(11, 0xbefe_0480);
    p[5] = 0xbf84_0006;
    reject(&p, "quiet target");
    p[5] = 0xbf84_0005;
    Exits::prove(&graph(&p), WaveSize::Wave64).unwrap();
    let mut p = sample("reduce");
    p.insert(4, 0xbe9f_0380);
    reject(&p, "coverage alias");
    let mut p = sample("reduce");
    p[7] = 0xbefe_041c;
    reject(&p, "restore");
}

#[test]
fn width_and_join_are_not_guesses() {
    let p = sample("reduce");
    assert!(Exits::prove(&graph(&p), WaveSize::Wave32).is_err());
    let mut narrow = p.clone();
    narrow[0] = 0xbe9e_037e;
    narrow[1] = 0xbefe_097e;
    narrow[4] = 0x8a1e_6a1e;
    narrow[7] = 0xbefe_031e;
    Exits::prove(&graph(&narrow), WaveSize::Wave32).unwrap();
    let mut p = sample("past");
    p[4] = 0xbf84_0002;
    reject(&p, "exit condition");
    p[4] = 0xbf84_0005;
    reject(&p, "coverage bypass");
}

#[test]
fn crossing_forward_edges_use_the_shared_selection_plan() {
    let mut p = sample("reduce");
    p.splice(
        3..3,
        [0xbf06_8081, 0xbf84_0002, 0xbf06_8080, 0xbf85_0001, SET],
    );
    let g = graph(&p);
    let proof = Exits::prove(&g, WaveSize::Wave64).unwrap();
    assert_eq!(proof.action(4), Action::Select);
    assert_eq!(proof.action(6), Action::Select);
    let plan = crate::regions::build(&g).unwrap();
    assert!(plan.loops.is_empty());
    assert!(
        plan.root
            .iter()
            .filter(|s| matches!(s.tail, crate::regions::Tail::Select { .. }))
            .count()
            >= 2
    );
}

#[test]
fn reject_non_color_incomplete_temporary_and_early_kill() {
    let mut p = sample("reduce");
    p[8] = 0xf800_1881;
    reject(&p, "final color");
    p[8] = 0xf800_180f;
    p[5] = 0xbf88_0005;
    reject(&p, "exit condition");
    let mut p = sample("vccz");
    p[8] = TEST;
    reject(&p, "temporary EXEC effect");
    let g = graph(&sample("reduce"));
    let proof = Exits::prove(&g, WaveSize::Wave64).unwrap();
    let mut t = Tx::new(&Options::graphics(Stage::Pixel, 0, 0x100));
    assert!(
        proof
            .guard_export(&mut t, 5, |_, _| panic!("early report"), 0)
            .is_err()
    );
    assert!(proof.condition(&mut t, 4, 0).is_err());
    assert!(t.m.body.is_empty());
}

fn capture(name: &str, g: &Graph, proof: &Exits<'_>) {
    use super::super::super::op;
    let mut o = Options::graphics(Stage::Pixel, 0, 0x100);
    o.wave64 = true;
    o.color_format = 9;
    o.float_mode = 0xc0;
    o.ieee = false;
    let mut t = Tx::new(&o);
    t.projected_masks = true;
    t.position_discard = true;
    t.flush = true;
    let void = t.m.t_void();
    let ty = t.m.t_fn(void);
    let main = t.m.id();
    let entry = t.m.id();
    t.m.emit_void(op::FUNCTION, &[void, main, 0, ty]);
    t.m.emit_void(op::LABEL, &[entry]);
    let splice = t.m.body.len();
    t.graphics_inputs(&o).unwrap();
    let helper = t.helper_invocation();
    let inactive = t.m.emit(op::LOAD, t.boolt, &[helper]);
    let real = t.not_b(inactive);
    let initial = t.bit(real);
    let zero = t.cu(0);
    t.set_sreg(126, initial);
    t.set_sreg(127, zero);
    let issue = t.var(1);
    let fault = t.var(0);
    assert!(
        proof
            .scalar_issue(&mut t, issue, real, false)
            .is_err_and(|e| e.to_string().contains("surviving representative"))
    );
    let mut merge = None;
    for (k, n) in g.nodes.iter().enumerate() {
        if let Some((target, label)) = merge
            && target == k
        {
            t.m.emit_void(op::BRANCH, &[label]);
            t.m.emit_void(op::LABEL, &[label]);
            merge = None;
        }
        if proof.kill_before(k) {
            assert!(merge.is_none());
            let x = t.vreg(5, zero);
            let f = t.f(x);
            let ty = t.m.t_f32();
            let dx = t.m.emit(207, ty, &[f]);
            let dx = t.u(dx);
            t.set_vreg(5, zero, dx);
            let witnessed = proof.scalar_issue(&mut t, issue, real, true).unwrap();
            let value = t.vreg(4, zero);
            let observed = t.sel(witnessed, value, zero);
            t.set_vreg(4, zero, observed);
            let mut reported = false;
            proof
                .guard_export(
                    &mut t,
                    k,
                    |_, ptr| {
                        assert_eq!(ptr, fault);
                        reported = true;
                    },
                    fault,
                )
                .unwrap();
            assert!(reported);
            t.export(&n.inst).unwrap();
            break;
        }
        match n.flow {
            Flow::Branch { taken, .. } => {
                let cond = proof.condition(&mut t, k, issue).unwrap();
                if matches!(proof.action(k), Action::Exit(_)) {
                    continue;
                }
                assert!(merge.is_none());
                let join = t.m.id();
                let run = t.m.id();
                t.m.emit_void(op::SELECTION_MERGE, &[join, 0]);
                t.m.emit_void(op::BRANCH_CONDITIONAL, &[cond, join, run]);
                t.m.emit_void(op::LABEL, &[run]);
                merge = Some((taken, join));
            }
            Flow::Next(_) => {
                if !proof.emit_mask(&mut t, k) {
                    t.inst(&n.inst).unwrap();
                }
            }
            _ => unreachable!(),
        }
    }
    t.m.emit_void(op::RETURN, &[]);
    t.m.emit_void(op::FUNCTION_END, &[]);
    let words = t.finish(main, splice, false);
    if let Some(dir) = std::env::var_os("PIXEXITS_DIR") {
        let path = std::path::PathBuf::from(dir).join(format!("{name}.spv"));
        let bytes: Vec<_> = words.into_iter().flat_map(u32::to_le_bytes).collect();
        relift_cache::write_if_changed(&path, &bytes).unwrap();
    }
}
