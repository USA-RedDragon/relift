use super::*;
use crate::Isa;
use crate::lower::fast_aot::{access, observe_form};
use crate::lower::fast_graph::OrdinaryGraph;

const END: u32 = 0xbf81_0000;
const FULL: u32 = 0xbefe_04c1;
const ONE: u32 = 0xbefe_0481;
const CVT: u32 = 0x7e04_1503;
const MAX: u32 = 0x7204_0903;
const ZERO: u32 = 0x7e04_0280;
const COPY: u32 = 0x7e14_0302;
const ADD: u32 = 0x4a14_0f02;
const LOWER: u32 = 0x7e14_1702;
const SCC: u32 = 0xbf84_0001;

fn check(words: &[u32], expected: Option<&str>) {
    let decoded = Graph::decode(Isa::Ps5, words).unwrap();
    let input = OrdinaryGraph::compare(words, &decoded).unwrap();
    let result = access(&input, 9);
    if let Some(name) = expected {
        let error = result.unwrap_err();
        assert!(
            error.ends_with(&format!("live high half at {name}")),
            "{error}"
        );
    } else {
        result.unwrap();
    }
}

#[test]
fn accumulator_reads_both_halves() {
    for op in [0xd51f8002, 0xd51f8102] {
        let src = 259 | (260 << 9);
        check(&[CVT, op, src, END], Some("V_MAC_F32"));
        check(&[CVT, ZERO, op, src, END], None);
    }
}

#[test]
fn fresh_proof_for_each_compact_write() {
    for op in [CVT, MAX] {
        check(&[op, END], None);
        check(&[op, LOWER, END], None);
        check(&[op, ADD, END], Some("V_ADD_NC_U32"));
        check(&[op, 0x7d84_0f02, END], Some("V_CMP_EQ_U32"));
        check(&[op, 0x7d84_0f03, END], None);
        check(&[op, 0xd58b_000a, 258, END], None);
        check(&[op, 0xd58b_080a, 258, END], Some("V_CVT_F32_F16"));
        check(&[op, 0x7e14_16f9, 0x0004_0602, END], None);
        check(&[op, 0x7e14_16f9, 0x0005_0602, END], Some("V_CVT_F32_F16"));
        check(&[op, 0xd834_0000, 0x0000_0204, END], Some("DS_WRITE_B32"));
        check(&[op, 0xd834_0000, 0x0000_0402, END], Some("DS_WRITE_B32"));
        check(&[op, 0xd834_0000, 0x0000_0504, END], None);
        check(&[op, 0xf800_0201, 0x0202_0203, END], None);
        check(&[op, 0xf800_0202, 0x0202_0203, END], Some("EXP"));
    }
    check(&[CVT, 0x7204_0902, LOWER, END], None);
    check(&[CVT, 0x7204_0902, ADD, END], Some("V_ADD_NC_U32"));
    check(&[CVT, 0x7e04_1502, END], Some("V_CVT_F16_F32"));
    check(&[CVT, 0x5e14_0f02, END], Some("V_CVT_PKRTZ_F16_F32"));
    check(&[CVT, 0x5e14_0507, END], Some("V_CVT_PKRTZ_F16_F32"));
    check(&[CVT, 0x5e04_0f03, END], None);
}

#[test]
fn held_and_copied_bytes_follow_their_new_locations() {
    check(&[CVT, COPY, ZERO, 0x7e16_170a, END], None);
    check(&[CVT, COPY, ZERO, 0x4a16_0f0a, END], Some("V_ADD_NC_U32"));
    check(&[CVT, COPY, 0x7e14_0280, ADD, END], Some("V_ADD_NC_U32"));
    check(
        &[CVT, 0x7e04_14f9, 0x0006_1403, ADD, END],
        Some("V_ADD_NC_U32"),
    );
    check(&[CVT, 0x7e04_14f9, 0x0006_1503, ADD, END], None);
    check(
        &[CVT, 0x7e14_02f9, 0x0005_0402, 0x7e16_170a, END],
        Some("V_CVT_F32_F16"),
    );
    check(&[CVT, 0x7e14_02f9, 0x0004_0402, 0x7e16_170a, END], None);
}

#[test]
fn both_edges_and_masked_replacements() {
    check(&[CVT, SCC, ZERO, ADD, END], Some("V_ADD_NC_U32"));
    check(&[CVT, SCC, LOWER, ZERO, ADD, END], None);
    check(
        &[FULL, CVT, ONE, ZERO, FULL, ADD, END],
        Some("V_ADD_NC_U32"),
    );
    check(&[FULL, CVT, ONE, ZERO, ADD, END], None);
    check(&[ONE, CVT, ONE, ZERO, FULL, ADD, END], None);
    check(
        &[CVT, 0xbefe_0480, 0x7e14_0502, END],
        Some("V_READFIRSTLANE_B32"),
    );
}

#[test]
fn mix_aliases_and_the_split_high_selector() {
    let src = 258 | 259 << 9 | 258 << 18 | 1 << 27;
    check(&[CVT, 0xcc20_400a, src, END], None);
    for control in [0, 0x4800, 0x6000] {
        check(
            &[CVT, 0xcc20_000a | control, src, END],
            Some("V_FMA_MIX_F32"),
        );
    }
    for (bits, mask) in [(0, 3), (1 << 27, 15), (1 << 28, 3)] {
        let g = Graph::decode(Isa::Ps5, &[0xcc0f_000a, 0x902 | bits, END]).unwrap();
        assert_eq!(reads(&g.nodes[0].inst, 2), mask);
    }
}

#[test]
fn cycle_and_physical_lane_union() {
    for (word, lanes) in [(ADD, 1 << 63), (LOWER, 0)] {
        let graph = Graph::decode(Isa::Ps5, &[word, CVT, 0xbf84_fffd, END]).unwrap();
        let mut rows = vec![RegisterAccess::default(); 4];
        rows[0] = observe_form(&graph.nodes[0].inst).unwrap();
        rows[1] = observe_form(&graph.nodes[1].inst).unwrap();
        let report = later(&graph, &rows, 1, 2, 1 << 63);
        assert_eq!(report.lanes, lanes);
    }
    let words = [FULL, CVT, ONE, ZERO, FULL, ADD, END];
    let g = Graph::decode(Isa::Ps5, &words).unwrap();
    let mut rows = Vec::new();
    for node in &g.nodes[..6] {
        rows.push(observe_form(&node.inst).unwrap());
    }
    rows.push(RegisterAccess::default());
    assert_eq!(later(&g, &rows, 1, 2, u64::MAX).lanes, !1);
}

#[test]
fn compressed_export_reads_only_enabled_pairs_and_stays_unadmitted() {
    for (en, read) in [(1, false), (2, false), (4, true), (8, true)] {
        let words = [CVT, 0xf800_0600 | en, 0x0202_0203, END];
        let g = Graph::decode(Isa::Ps5, &words).unwrap();
        let rows = vec![RegisterAccess::default(); 3];
        let result = later(&g, &rows, 0, 2, 1);
        assert_eq!(result.first, read.then_some("EXP"));
        let ordinary = OrdinaryGraph::compare(&words, &g).unwrap();
        assert!(
            access(&ordinary, 9)
                .unwrap_err()
                .contains("compressed export")
        );
    }
}

#[test]
fn image_address_slices() {
    use crate::Decode;

    let mask = |op: u32, dim: u32, packed: bool, base: u32, extra: Option<u32>, v: u32| {
        let w = 0xf000_0100 | op << 18 | dim << 3 | u32::from(extra.is_some()) << 1;
        let z = base | u32::from(packed) << 30;
        let i = Isa::Ps5.decode(&[w, z, extra.unwrap_or_default()]).unwrap();
        reads(&i, v)
    };
    for op in [0, 39] {
        for (dim, n) in [(0, 1_u32), (1, 2), (4, 2), (5, 3)] {
            for at in 0..=n {
                let full = if at < n { 15 } else { 0 };
                let packed = match n.saturating_sub(2 * at) {
                    0 => 0,
                    1 => 3,
                    _ => 15,
                };
                assert_eq!(mask(op, dim, false, 2, None, 2 + at), full);
                assert_eq!(mask(op, dim, true, 2, None, 2 + at), packed);
            }
        }
        assert_eq!(mask(op, 5, true, 2, Some(9), 9), 3);
        assert_eq!(mask(op, 5, true, 2, Some(2), 2), 15);
        assert_eq!(mask(op, 5, false, 2, Some(0x0904), 3), 0);
        assert_eq!(mask(op, 5, false, 2, Some(0x0904), 9), 15);
        assert_eq!(mask(op, 1, false, 2, Some(0x0109), 3), 15);
        assert_eq!(mask(op, 1, true, 2, Some(9), 3), 15);
        assert_eq!(mask(op, 1, false, 255, None, 3), 15);
    }
    assert_eq!(mask(14, 5, false, 2, None, 3), 0);
    assert_eq!(mask(14, 5, false, 2, None, 2), 15);
    assert_eq!(mask(14, 5, true, 2, None, 2), 3);
    assert_eq!(mask(1, 1, true, 2, None, 3), 15);
}
