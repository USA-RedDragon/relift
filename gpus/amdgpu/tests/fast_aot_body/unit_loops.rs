use super::*;
use relift_gpu_amdgpu::lower::fast_body::{LOOP_LIMIT, LOOP_ROOT, loop_stop};

const USERS11: [u8; 11] = [0, 1, 2, 4, 5, 6, 7, 8, 9, 10, 11];

/// The ordinary unit prefix supplies the active mask and a literal initial Z.
/// Only worker zero enters the arm containing the descriptor and loop.
fn counted(extra: &[u32]) -> Vec<u32> {
    let mut words = loops::counted(extra);
    words.splice(..10, body(false).into_iter().take(3));
    words
}

fn check(words: &[u32]) -> Result<Contract<'_>, String> {
    let ordinary = Graph::decode(Isa::Ps5, words).unwrap();
    let controls = with_count(0, 1, 11).unwrap();
    Contract::check_unit(words, &ordinary, controls)
}

#[test]
fn bounded_unit_dispatch() {
    let words = counted(&[]);
    let ordinary = Graph::decode(Isa::Ps5, &words).unwrap();
    assert_eq!(
        OrdinaryGraph::compare(&words, &ordinary).unwrap_err(),
        "FAST graph backward edge"
    );
    let c = check(&words).expect("checked single-phase loop");
    assert!(c.graph().cyclic());
    assert_eq!(c.barrier(), None);
    assert_eq!(c.limits().lds_words, 0);
    assert!(c.open().required.contains(&Obligation::UnitGroupDraw));
    assert!(!c.open().required.contains(&Obligation::DirectPointDraw));
    assert_eq!(loop_stop(LOOP_LIMIT), Some("FAST loop turn limit"));
    assert_eq!(loop_stop(LOOP_ROOT), Some("FAST loop root mismatch"));
    for waves in [1, 2] {
        let module = emit(&c, waves, &USERS11, false).unwrap();
        completion_only(&module.compute);
        fixture(&format!("unit_loop{waves}"), "reader", &module.reader);
        for turns in [0, 1, 17, 64, 65, u32::MAX] {
            Case {
                turns: Some(turns),
                ..Case::default()
            }
            .check(&format!("unit_loop{waves}_{turns}"), &module);
        }
        if waves == 2 {
            Case {
                turns: Some(1),
                split_root: true,
                ..Case::default()
            }
            .check("unit_split_root", &module);
        }
    }
}

/// Reuse the waited limit but reset the induction register independently.
/// Even with no further memory effects, reusing a previous guard's count
/// would fault the next successful test instead of publishing.
#[test]
fn independent_unit_guards() {
    let mut words = counted(&[]);
    let tail = [0xbe9d0380, 0xbf0a1c1d, 0xbf840002, 0x811d811d, 0xbf82fffc];
    for count in 2..=9 {
        let at = words.iter().position(|&w| w == 0x887c0802).unwrap();
        for branch in &mut words[3..5] {
            *branch += tail.len() as u32;
        }
        words.splice(at..at, tail);
        if count == 9 {
            assert_eq!(check(&words).unwrap_err(), "FAST graph backward edge");
        } else if matches!(count, 2 | 4) {
            let c = check(&words).unwrap();
            for waves in [1, 2] {
                let module = emit(&c, waves, &USERS11, false).unwrap();
                completion_only(&module.compute);
                Case {
                    turns: Some(17),
                    ..Case::default()
                }
                .check(&format!("unit_multi{count}_{waves}"), &module);
            }
        }
    }
}

#[test]
fn reject_wrong_domain_and_repeated_effects() {
    let words = counted(&[]);
    let ordinary = Graph::decode(Isa::Ps5, &words).unwrap();
    assert_eq!(
        Contract::check_unit(&words, &ordinary, with_users(11)).unwrap_err(),
        "FAST unit controls"
    );
    assert!(check(&loops::counted(&[])).is_err());
    for extra in [
        &[ALLOC][..],
        &[BARRIER],
        &[PRIM, 7],
        &[0xe0701000, 0x80010601],
    ] {
        assert!(check(&counted(extra)).is_err());
    }
    for (prefix, reason) in [
        (&[0xe0701000, 0x80010601][..], "FAST store"),
        (&[0xd8d80000, 0x06000000], "FAST unit LDS"),
    ] {
        let mut altered = words.clone();
        altered.splice(3..3, prefix.iter().copied());
        assert_eq!(check(&altered).unwrap_err(), reason);
    }
}

#[test]
fn reject_unwaited_or_changed_bound() {
    for (relative, replacement) in [
        (2, 0xbf800000),
        (5, 0xbf800000),
        (7, 0xbf0b1c1d),
        (15, 0x811d821d),
    ] {
        let mut words = counted(&[]);
        let at = words.iter().position(|&w| w == 0xf4080605).unwrap();
        words[at + relative] = replacement;
        assert_eq!(check(&words).unwrap_err(), "FAST graph backward edge");
    }
    assert!(check(&counted(&[0xbe9c0380])).is_err());
    let words = counted(&[0xf42007cc, 0xfa000004]);
    let c = check(&words).unwrap();
    assert_eq!(prove(c.graph()), Err("scalarOverwrite"));
}
