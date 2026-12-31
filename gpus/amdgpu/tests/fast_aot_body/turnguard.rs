use super::*;

const CMP: u32 = 0x7c00_241d | (145 << 17);
const EXIT: u32 = 0xbf88_0000;
const STEP: u32 = 0x8114_811d;
const COPY: u32 = 0xbe9d_0314;
const NOP: u32 = 0xbf80_0000;

/// Retain the waited descriptor and one scalar read per successful turn.
/// The fourth active lane takes the full limit; others retire separately.
fn split(extra: &[u32]) -> Vec<u32> {
    let mut words = loops::counted(extra);
    let h = words.iter().position(|&w| w == 0xbf0a_1c1d).unwrap();
    words[h] = CMP;
    words[h + 1] = EXIT | (words[h + 1] & 0xffff);
    words[h + 6] = STEP;
    words[h + 8] = COPY;
    words
}

const NEXT: u32 = 0x7c00_2414 | (129 << 17);
const SAVE: u32 = 0xbe90_246a;
const RESTORE: u32 = 0xbefe_0410;

/// Compare the successor before testing the current counter. Restore
/// the current mask before writing the position, including retiring lanes.
fn early(extra: &[u32]) -> Vec<u32> {
    let mut words = split(extra);
    let h = words.iter().position(|&w| w == CMP).unwrap();
    words[h + 6] = NOP;
    words[h + 1] += 2;
    words[h + 9 + extra.len()] -= 4;
    insert(&mut words, h + 7, &[SAVE, RESTORE]);
    insert(&mut words, h, &[STEP, NEXT]);
    words
}

fn checked(words: &[u32]) -> Result<Contract<'_>, String> {
    let graph = Graph::decode(Isa::Ps5, words).unwrap();
    Contract::check_turn_guarded(words, &graph, with_users(11))
}

#[test]
fn signed_limits() {
    boundaries(&split(&[]), "signed");
}

#[test]
fn early_limits() {
    boundaries(&early(&[]), "early");
}

fn boundaries(words: &[u32], tag: &str) {
    let ordinary = Graph::decode(Isa::Ps5, words).unwrap();
    assert_eq!(
        OrdinaryGraph::compare(words, &ordinary).unwrap_err(),
        "FAST graph backward edge"
    );
    let c = checked(words).expect("guarded signed pretest");
    for waves in [1, 2] {
        let module = emit(&c, waves, &loops::USERS11, false).unwrap();
        assert!(
            module
                .rows
                .iter()
                .any(|&(reg, lanes)| reg == 18 && lanes & 15 == 15)
        );
        fixture(&format!("{tag}{waves}"), "reader", &module.reader);
        for turns in [0, 1, 63, 64, 65, 255] {
            Case {
                turns: Some(turns),
                signed: true,
                ..Case::default()
            }
            .check(&format!("{tag}{waves}_{turns}"), &module);
        }
    }
}

fn insert(words: &mut Vec<u32>, at: usize, payload: &[u32]) {
    for branch in &mut words[10..12] {
        *branch += payload.len() as u32;
    }
    words.splice(at..at, payload.iter().copied());
}

#[test]
fn independent_snapshot_and_signed_guards() {
    mixed(split(&[]), CMP, "both");
    mixed(early(&[]), STEP, "pair");
}

fn with_snapshot(mut words: Vec<u32>, header: u32) -> Vec<u32> {
    let h = words.iter().position(|&w| w == header).unwrap();
    insert(
        &mut words,
        h - 1,
        &[
            0xbe9d_0380,
            0xbf0a_1c1d,
            0xbf84_0002,
            0x811d_811d,
            0xbf82_fffc,
        ],
    );
    words
}

#[test]
fn mixed_guards_cannot_be_recorded_as_snapshots() {
    let words = with_snapshot(early(&[]), STEP);
    let c = checked(&words).expect("mixed lookahead and snapshot guards");
    assert_eq!(c.graph().loop_guards(), Err("FAST non-snapshot guard"));
}

fn mixed(words: Vec<u32>, header: u32, tag: &str) {
    let words = with_snapshot(words, header);
    let c = checked(&words).unwrap();
    for waves in [1, 2] {
        let module = emit(&c, waves, &loops::USERS11, false).unwrap();
        Case {
            turns: Some(64),
            signed: true,
            ..Case::default()
        }
        .check(&format!("{tag}{waves}"), &module);
    }
}

#[test]
fn reject_unproved_pretest_or_return() {
    let words = split(&[]);
    let h = words.iter().position(|&w| w == CMP).unwrap();
    for (at, replacement) in [
        (h - 1, 0xbe9d_0381),
        (h - 1, 0xbe9d_0302),
        (h, CMP | (64 << 17)),
        (h, CMP ^ (16 << 17)),
        (h, CMP ^ (3 << 17)),
        (h, (CMP & !511) | 128),
        (h + 1, words[h + 1] ^ (1 << 16)),
        (h + 1, words[h + 1] - 1),
        (h + 6, 0x8114_821d),
        (h + 6, 0x8014_811d),
        (h + 6, 0x811d_811d),
        (h + 7, 0xbe94_0380),
        (h + 7, 0xbe94_0480),
        (h + 7, 0xbf84_0001),
        (h + 8, NOP),
        (h + 8, 0xbe9d_031e),
        (h + 9, 0xbf89_fff6),
    ] {
        let mut changed = words.clone();
        changed[at] = replacement;
        assert!(
            checked(&changed).is_err(),
            "mutation at {at}: {replacement:#x}"
        );
    }
    for (at, issue) in [
        (h, &[0xf420_07cc, 0xfa00_0004][..]),
        (h + 1, &[FULL]),
        (h + 6, &[0xbf84_0001]),
        (h + 6, &[0xbe9d_0380]),
    ] {
        let mut changed = words.clone();
        changed[h + 9] -= issue.len() as u32;
        if at > h + 1 {
            changed[h + 1] += issue.len() as u32;
        }
        insert(&mut changed, at, issue);
        assert!(checked(&changed).is_err());
    }
}

#[test]
fn reject_effects_reactivation_and_wait_hazards() {
    for extra in [
        &[0x7e24_0280][..],
        &[FULL],
        &[0xbe9d_0380],
        &[STEP],
        &[ALLOC],
        &[BARRIER],
        &[PRIM, 7],
        &[0xd8d8_0000, 0x0600_0000],
        &[0xe070_1000, 0x8001_0601],
        &[0xbf84_0001],
    ] {
        assert!(checked(&split(extra)).is_err(), "extra {extra:x?}");
    }
    let pending = split(&[0xf420_07cc, 0xfa00_0004]);
    let c = checked(&pending).unwrap();
    assert_eq!(prove(c.graph()), Err("scalarOverwrite"));
    assert!(emit(&c, 1, &loops::USERS11, false).is_err());
    let mut words = split(&[]);
    let barrier = words.iter().position(|&w| w == BARRIER).unwrap();
    words[barrier] = NOP;
    assert!(checked(&words).is_err());
}

#[test]
fn refuse_partition_and_excess_work() {
    reject_partition(split(&[]), CMP);
    reject_partition(early(&[]), STEP);
    let long = split(&vec![NOP; 8192]);
    assert_eq!(checked(&long).unwrap_err(), "FAST loop work budget");
}

fn reject_partition(mut words: Vec<u32>, header: u32) {
    let h = words.iter().position(|&w| w == header).unwrap();
    insert(
        &mut words,
        h - 1,
        &[
            0xbe8e_047e,
            0x7e14_0501,
            0x7d84_020a,
            0xbe8c_246a,
            0x8afe_7e0c,
            0xbf89_fffb,
            0xbefe_040e,
        ],
    );
    assert!(checked(&words).is_err());
}

#[test]
fn reject_early_hazards() {
    let words = early(&[]);
    let h = words.iter().position(|&w| w == STEP).unwrap();
    let save = h + 9;
    assert_eq!(&words[save..save + 4], &[SAVE, RESTORE, 0x7e0c_021e, COPY]);
    for (at, bad) in [
        (h - 1, 0xbe9d_0381),
        (h, 0x8114_821d),
        (h, 0x811d_811d),
        (h + 1, NEXT ^ 1),
        (h + 1, NEXT ^ (1 << 9)),
        (h + 1, CMP),
        (h + 2, NEXT),
        (h + 3, words[h + 3] ^ (1 << 16)),
        (h + 8, 0xbe94_0380),
        (h + 8, STEP),
        (h + 8, 0xbf84_0001),
        (save, NOP),
        (save, 0xbe94_246a),
        (save + 1, FULL),
        (save + 1, RESTORE + 2),
        (save + 1, NOP),
        (save + 3, NOP),
    ] {
        let mut changed = words.clone();
        changed[at] = bad;
        assert!(checked(&changed).is_err(), "mutation at {at}");
    }
    for (at, payload) in [
        (h, &[0xd761_0013, (128 << 9) | 128][..]),
        (h + 1, &[0xf420_07cc, 0xfa00_0004]),
        (h + 2, &[0xe070_1000, 0x8001_0601]),
        (h + 3, &[PRIM, 7]),
        (save + 1, &[0xbe91_0380]),
        (save + 1, &[FULL]),
        (save + 1, &[0xbf84_0001]),
        (save + 3, &[0xbf84_0001]),
    ] {
        let mut changed = words.clone();
        changed[h + 13] -= payload.len() as u32;
        if at > h + 3 {
            changed[h + 3] += payload.len() as u32;
        }
        insert(&mut changed, at, payload);
        assert!(checked(&changed).is_err(), "insert at {at}");
    }
    for extra in [
        &[FULL][..],
        &[BARRIER],
        &[ALLOC],
        &[0x7e24_0280],
        &[STEP],
        &[PRIM, 7],
    ] {
        assert!(checked(&early(extra)).is_err());
    }
    let register_control = early(&[0xbe90_1f00]);
    assert_eq!(
        checked(&register_control).unwrap_err(),
        "FAST graph register control"
    );
    let pending = early(&[0xf420_07cc, 0xfa00_0004]);
    let c = checked(&pending).unwrap();
    assert_eq!(prove(c.graph()), Err("scalarOverwrite"));
    assert!(emit(&c, 1, &loops::USERS11, false).is_err());
    let long = early(&vec![NOP; 8192]);
    assert_eq!(checked(&long).unwrap_err(), "FAST loop work budget");
}

/// Issue before losing lanes. A restored lane still needs its load to
/// retire before use, independently of the intervening EXEC changes.
#[test]
fn restored_lanes_need_wait() {
    for wait in [NOP, VM0] {
        let mut words = early(&[wait, 0x7e28_0313]);
        let h = words.iter().position(|&w| w == STEP).unwrap();
        words[h + 3] += 2;
        words[h + 15] -= 2;
        insert(&mut words, h + 9, &[0xe030_1004, 0x8006_1301]);
        let c = checked(&words).unwrap();
        if wait == VM0 {
            prove(c.graph()).unwrap();
        } else {
            assert_eq!(prove(c.graph()), Err("vmRead"));
            assert!(emit(&c, 1, &loops::USERS11, false).is_err());
        }
    }
}

/// A write under the smaller mask cannot serve every restored lane.
#[test]
fn restored_lanes_need_entry_bytes() {
    let mut words = early(&[0x7e28_0313]);
    let h = words.iter().position(|&w| w == STEP).unwrap();
    words[h + 3] += 1;
    words[h + 14] -= 1;
    insert(&mut words, h + 10, &[0x7e26_0280]);
    let c = checked(&words).unwrap();
    let uses = analyze(c.graph(), 11).unwrap();
    assert!(
        uses.iter()
            .any(|site| site.register == Vector(19) && site.verdict == Verdict::Entry(u64::MAX))
    );
}
