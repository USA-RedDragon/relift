use Verdict::{Entry, Proven};
use relift_gpu_amdgpu::{
    Isa,
    cfg::Graph,
    lower::{
        Register::Vector,
        fast_graph::OrdinaryGraph,
        fast_ready::{Verdict, analyze},
    },
};

const END: u32 = 0xbf810000;
const FULL: u32 = 0xbefe04c1;
const WRITE: u32 = 0x7e180280;
const READ: u32 = 0x7e14030c;
const SAVE_AND: u32 = 0xbe902408;
const SAVE_OR: u32 = 0xbe902508;
const RESTORE: u32 = 0xbefe0410;
const SKIP_ZERO: u32 = 0xbf840001;
const NOP: u32 = 0xbf800000;

fn demand(code: &[u32]) -> Verdict {
    let graph = Graph::decode(Isa::Ps5, code).unwrap();
    let ordinary = OrdinaryGraph::compare(code, &graph).unwrap();
    let report = analyze(&ordinary, 7).unwrap();
    report
        .iter()
        .find(|site| site.register == Vector(12))
        .unwrap()
        .verdict
}

#[test]
fn saved_mask_covers_restored_lanes() {
    for save in [SAVE_AND, SAVE_OR] {
        assert_eq!(
            demand(&[WRITE, save, FULL, RESTORE, READ, END]),
            Proven,
            "restore lost written lanes"
        );
        for overwrite in [0xbe9003c1, 0xbe9103c1] {
            assert_eq!(
                demand(&[WRITE, save, overwrite, RESTORE, READ, END]),
                Entry(u64::MAX)
            );
        }
    }
}

#[test]
fn same_scc_guards_both_sites() {
    let mut code = [FULL, SKIP_ZERO, WRITE, NOP, SKIP_ZERO, READ, END];
    assert_eq!(demand(&code), Proven);
    code[3] = SAVE_OR;
    assert_eq!(demand(&code), Entry(u64::MAX));
    code[3] = NOP;
    code[4] = 0xbf850001;
    assert_eq!(demand(&code), Entry(u64::MAX));
}

#[test]
fn widened_export_needs_input() {
    assert_eq!(
        demand(&[SAVE_AND, WRITE, RESTORE, 0xf8000941, 0x0403020c, END]),
        Entry(u64::MAX)
    );
}

#[test]
fn inactive_lane_can_still_be_read() {
    assert_eq!(
        demand(&[WRITE, SAVE_AND, RESTORE, 0x7e14050c, END]),
        Entry(1)
    );
    assert_eq!(
        demand(&[WRITE, SAVE_AND, RESTORE, 0xd760000a, 0x0000090c, END]),
        Entry(u64::MAX)
    );
}
const COPY: u32 = 0xbe90047e;

#[test]
fn whole_block_survives_nested_mask_updates() {
    let mut code = vec![WRITE, COPY];
    for dst in 13..=24 {
        code.push(0x10000f02 | (dst << 17));
    }
    code.extend([CMPX, 0xbf880002, CMPX, 0xbf880000, RESTORE]);
    let start = code.len();
    for src in 12..=24 {
        code.push(0x7e140300 | src);
    }
    code.push(END);
    let graph = Graph::decode(Isa::Ps5, &code).unwrap();
    let ordinary = OrdinaryGraph::compare(&code, &graph).unwrap();
    let report = analyze(&ordinary, 7).unwrap();
    for src in 12..=24 {
        assert!(report.iter().any(|site| site.word >= start
            && site.register == Vector(src)
            && site.verdict == Proven));
    }
}

const CMPX: u32 = 0x7da80f02;
const IF_EMPTY: u32 = 0xbf880001;

#[test]
fn copy_before_write_and_nested_empty_edges() {
    let mut code = [COPY, WRITE, CMPX, IF_EMPTY, CMPX, RESTORE, READ, END];
    assert_eq!(demand(&code), Proven, "copied mask lost written lanes");
    code.swap(1, 2);
    assert_eq!(demand(&code), Entry(u64::MAX));
}

#[test]
fn changed_copy_on_one_path_loses_relation() {
    let code = [COPY, WRITE, CMPX, IF_EMPTY, 0xbe9103c1, RESTORE, READ, END];
    assert_eq!(demand(&code), Entry(u64::MAX));
}

#[test]
fn partial_destination_cannot_cover_restored_lanes() {
    let code = [COPY, 0x7e1802f9, 0x00061401, CMPX, RESTORE, READ, END];
    let graph = Graph::decode(Isa::Ps5, &code).unwrap();
    let ordinary = OrdinaryGraph::compare(&code, &graph).unwrap();
    let report = analyze(&ordinary, 7).unwrap();
    let site = report
        .iter()
        .find(|site| site.word == 5 && site.register == Vector(12))
        .unwrap();
    assert_eq!(site.verdict, Entry(u64::MAX));
}
