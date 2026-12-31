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

fn checked(words: &[u32]) -> Result<Contract<'_>, String> {
    let graph = Graph::decode(Isa::Ps5, words).unwrap();
    Contract::check_turn_guarded(words, &graph, with_users(11))
}

#[test]
fn signed_limits() {
    let words = split(&[]);
    let ordinary = Graph::decode(Isa::Ps5, &words).unwrap();
    assert_eq!(
        OrdinaryGraph::compare(&words, &ordinary).unwrap_err(),
        "FAST graph backward edge"
    );
    let c = checked(&words).expect("guarded signed pretest");
    for waves in [1, 2] {
        let module = emit(&c, waves, &loops::USERS11, false).unwrap();
        assert!(
            module
                .rows
                .iter()
                .any(|&(reg, lanes)| reg == 18 && lanes & 15 == 15)
        );
        fixture(&format!("signed{waves}"), "reader", &module.reader);
        for turns in [0, 1, 63, 64, 65, 255] {
            Case {
                turns: Some(turns),
                signed: true,
                ..Case::default()
            }
            .check(&format!("signed{waves}_{turns}"), &module);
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
    let mut words = split(&[]);
    let h = words.iter().position(|&w| w == CMP).unwrap();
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
    let c = checked(&words).unwrap();
    for waves in [1, 2] {
        let module = emit(&c, waves, &loops::USERS11, false).unwrap();
        Case {
            turns: Some(64),
            signed: true,
            ..Case::default()
        }
        .check(&format!("both{waves}"), &module);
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
    let mut words = split(&[]);
    let h = words.iter().position(|&w| w == CMP).unwrap();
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
    let long = split(&vec![NOP; 8192]);
    assert_eq!(checked(&long).unwrap_err(), "FAST loop work budget");
}
