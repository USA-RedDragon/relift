use super::super::op;
use super::*;
use crate::Isa;
use crate::lower::{Options, Stage};

const PREFIX: [u32; 4] = [0xbe9e047e, 0xbefe0a7e, 0x7e040280, 0x7e060280];
const SAMPLE: [u32; 3] = [0xf0800f09, 0x00400402, 0xbf8c0000];
const REDUCE: [u32; 2] = [0x7c080702, 0x8a9e6a1e];
const EXPORT: [u32; 4] = [0xbefe041e, 0xf800180f, 0x07060504, 0xbf810000];
const NULL: [u32; 3] = [0xf8001890, 0, 0xbf810000];

fn program(parts: &[&[u32]]) -> Graph {
    Graph::decode(Isa::Ps5, &parts.concat()).unwrap()
}

#[test]
fn saved_reduction_keeps_helpers_through_the_last_sample() {
    let graph = program(&[&PREFIX, &REDUCE, &SAMPLE, &EXPORT]);
    let c = Coverage::prove(&graph, WaveSize::Wave64).unwrap();
    let x = c.writer(2, &[]).unwrap();
    let y = c.writer(3, &[]).unwrap();
    let value = c.sample(6, &[x, y]).unwrap();
    assert!(c.writer(8, &[value]).is_err());
    assert!(c.sample(6, &[x, value]).is_err());
    assert!(c.commit(6).is_err());
    assert!(c.needs_kill(9));
    assert!(c.commit(9).is_ok());
}

#[test]
fn terminal_reduction_after_sampling_kills_before_exports() {
    let graph = program(&[&PREFIX, &SAMPLE, &REDUCE, &[0xbf840004], &EXPORT, &NULL]);
    let c = Coverage::prove(&graph, WaveSize::Wave64).unwrap();
    let x = c.writer(2, &[]).unwrap();
    let y = c.writer(3, &[]).unwrap();
    c.sample(4, &[x, y]).unwrap();
    assert!(c.commit(12).is_err());
    let mut tx = Tx::new(&Options::graphics(Stage::Pixel, 0, 0));
    assert!(c.guard_export(&mut tx, 8).is_err());
    assert!(tx.m.body.is_empty());
    c.guard_export(&mut tx, 10).unwrap();
    let mut words = tx.m.body.as_slice();
    let mut ops = Vec::new();
    while !words.is_empty() {
        let (inst, tail) = words.split_at((words[0] >> 16) as usize);
        ops.push(inst);
        words = tail;
    }
    let [eq, merge, branch, kill_label, kill, pass_label] = &ops[ops.len() - 6..] else {
        unreachable!()
    };
    assert_eq!(eq[0] as u16, op::I_EQUAL);
    assert_eq!(merge[0] as u16, op::SELECTION_MERGE);
    assert_eq!(branch[0] as u16, op::BRANCH_CONDITIONAL);
    assert_eq!(branch[1], eq[2]);
    assert_eq!(branch[2], kill_label[1]);
    assert_eq!(kill[0] as u16, op::KILL);
    assert_eq!(branch[3], pass_label[1]);
    assert_eq!(merge[1], pass_label[1]);
    assert_ne!(kill_label[1], pass_label[1]);
}

#[test]
fn coverage_rejects_wave_guesses_and_post_exit_samples() {
    for branch in [0xbf860004, 0xbf880004] {
        let graph = program(&[&PREFIX, &SAMPLE, &REDUCE, &[branch], &EXPORT, &NULL]);
        assert!(Coverage::prove(&graph, WaveSize::Wave64).is_err());
    }
    let graph = program(&[&PREFIX, &REDUCE, &[0xbf840007], &SAMPLE, &EXPORT, &NULL]);
    assert!(Coverage::prove(&graph, WaveSize::Wave64).is_err());
    let graph = program(&[&PREFIX, &[0x7c280702], &SAMPLE, &EXPORT]);
    assert!(Coverage::prove(&graph, WaveSize::Wave64).is_err());
    let graph = program(&[&PREFIX, &SAMPLE, &[0xbe9f0380], &EXPORT]);
    assert!(Coverage::prove(&graph, WaveSize::Wave64).is_err());
}

#[test]
fn sampled_wait_is_neither_export_nor_kill() {
    let tail = [
        0xbefe041e, 0xf800140f, 0x504, 0xbf8c0000, 0xf8000811, 7, 0xbf810000,
    ];
    let graph = program(&[&PREFIX, &REDUCE, &SAMPLE, &tail]);
    let wave = WaveSize::Wave64;
    assert!(Coverage::prove(&graph, wave).is_err());
    let proof = Coverage::sampled_mrt(&graph, wave).unwrap();
    proof.commit(9).unwrap();
    assert!(proof.needs_kill(9));
    assert!(proof.commit(10).is_err());
    assert!(!proof.needs_kill(10));
    proof.commit(11).unwrap();
    assert!(!proof.needs_kill(11));
    assert!(proof.commit(12).is_err());
    let branch = program(&[&PREFIX, &SAMPLE, &[0xbf840001, 0xbf800000], &tail]);
    assert!(Coverage::sampled_mrt(&branch, wave).is_err());
    let null = program(&[&PREFIX, &REDUCE, &SAMPLE, &[0xbf840007], &tail, &NULL]);
    assert!(Coverage::sampled_mrt(&null, wave).is_err());
}

#[test]
fn vcc_as_saved_coverage_must_survive_intact() {
    let mut prefix = PREFIX;
    prefix[0] = 0xbeea047e;
    let mut export = EXPORT;
    export[0] = 0xbefe046a;
    let graph = program(&[&prefix, &SAMPLE, &export]);
    let c = Coverage::prove(&graph, WaveSize::Wave64).unwrap();
    assert!(!c.needs_kill(7));
    c.commit(7).unwrap();
    let graph = program(&[&prefix, &SAMPLE, &REDUCE[..1], &export]);
    assert!(Coverage::prove(&graph, WaveSize::Wave64).is_err());
}

#[test]
fn sampled_wave32_coverage() {
    let narrow = [0xbe9e037e, 0xbefe097e, PREFIX[2], PREFIX[3]];
    let mut end = EXPORT;
    end[0] = 0xbefe031e;
    for (wave, prefix, tail, reduction, quad) in [
        (WaveSize::Wave32, narrow, end, 0x8a1e6a1e, 0xbe982c6a),
        (WaveSize::Wave64, PREFIX, EXPORT, REDUCE[1], 0xbe982d6a),
    ] {
        let graph = program(&[&prefix, &[REDUCE[0], reduction], &SAMPLE, &tail]);
        assert!(Coverage::prove(&graph, wave).unwrap().needs_kill(9));
        let wrong = [REDUCE[0], reduction ^ 0x800000];
        let graph = program(&[&prefix, &wrong, &SAMPLE, &tail]);
        assert!(Coverage::prove(&graph, wave).is_err());
        for op in [quad, quad ^ 0x100] {
            let graph = program(&[&prefix, &[REDUCE[0], op], &SAMPLE, &tail]);
            let proof = Coverage::prove(&graph, wave);
            if wave == WaveSize::Wave32 && op == 0xbe982d6a {
                assert!(proof.is_err());
                continue;
            }
            let c = proof.unwrap();
            let step = c.data[5].unwrap();
            assert!(!step.projected());
            let span = if op == 0xbe982c6a { 1 } else { 3 };
            assert_eq!(step.writes(), span << 24);
            assert_eq!((c.save, c.helpers.end), (0, 8));
            assert!(!c.needs_kill(9));
            c.commit(9).unwrap();
        }
        let graph = program(&[&prefix, &[0xbe9f0380], &SAMPLE, &tail]);
        assert_eq!(
            Coverage::prove(&graph, wave).is_ok(),
            wave == WaveSize::Wave32
        );
    }
}
