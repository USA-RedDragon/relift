//! Discovery on synthetic cartridges built with
//! `relift_pokemini_formats::synth` and hand-assembled S1C88, never game
//! data: vector slot seeding, a far jump through `LD NB`, calls and
//! returns across banks, conditional branches, a bounded jump table, BIOS
//! calls as HLE boundaries, code stored to RAM and the misses nothing
//! resolves.

use relift_pokemini_analyze::{CodeSrc, Config, Report, UnresolvedKind, analyze as discover, slot};
use relift_pokemini_formats::synth::{Spec, jump, rom};

const LOOP: &[u8] = &[0xF1, 0xFF];

fn cart(vectors: Option<Vec<[u8; 6]>>, code: &[(u32, &[u8])]) -> Vec<u8> {
    let mut r = rom(&Spec {
        len: 128 * 1024,
        vectors,
        ..Spec::default()
    });
    for (at, bytes) in code {
        let o = *at as usize;
        r[o..o + bytes.len()].copy_from_slice(bytes);
    }
    r
}

fn reset_to(target: u32) -> Vec<[u8; 6]> {
    let mut v = vec![[0xFF; 6]; 27];
    v[0] = jump(slot(0), target);
    v
}

fn clean(r: &Report) {
    assert!(r.unresolved.is_empty(), "{}", r.stop_report());
    assert!(!r.stats.truncated);
}

#[test]
fn the_reset_slot_and_every_slot_that_is_not_blank_are_roots() {
    let mut v = reset_to(0x2200);
    v[3] = jump(slot(3), 0x2210);
    v[9] = [0; 6];
    v[26] = jump(slot(26), 0x2220);
    let r = analyze(
        &cart(
            Some(v),
            &[(0x2200, LOOP), (0x2210, &[0xF9]), (0x2220, &[0xF9])],
        ),
        Config::default(),
    );
    clean(&r);
    assert_eq!(r.slots.keys().copied().collect::<Vec<_>>(), [0, 3, 26]);
    for a in [
        slot(0),
        slot(0) + 3,
        0x2200,
        slot(3),
        0x2210,
        slot(26),
        0x2220,
    ] {
        assert!(r.found(a), "{a:x}");
    }
    assert!(!r.found(slot(9)), "a blank slot is not code");
    assert!(!r.found(slot(4)));
}

#[test]
fn the_default_synthetic_header_seeds_all_27_slots() {
    let r = analyze(&cart(None, &[(0x21D0, &[0xF9])]), Config::default());
    assert_eq!(r.slots.len(), 27);
    assert!(r.found(0x21D0));
    assert_eq!(r.count(&[UnresolvedKind::Return]), 1, "{}", r.stop_report());
}

#[test]
fn ld_nb_then_jrl_reaches_the_bank_and_a_call_returns_into_it() {
    let r = analyze(
        &cart(
            Some(reset_to(0x2200)),
            &[
                (0x2200, &[0xCE, 0xC4, 0x02, 0xF3, 0xFB, 0x5E]),
                (0x1_0100, &[0xF2, 0xFE, 0xA1, 0xF1, 0xFF]),
                (0x2300, &[0xF8]),
            ],
        ),
        Config::default(),
    );
    clean(&r);
    assert!(r.found(0x1_0100), "bank 2 offset 0x100");
    assert!(r.found(0x2300), "the common routine");
    assert!(r.found(0x1_0103), "the return lands in bank 2");
    assert!(r.blocks().contains(&(0x1_0100, 2)));
    assert!(r.blocks().contains(&(0x1_0103, 2)));
    assert!(!r.found(0x8100), "bank 1 is not reached");
    assert!(r.entries.contains(&0x1_0100), "a far jump is an entry");
    assert!(r.entries.contains(&0x2300), "a call target is an entry");
}

#[test]
fn both_sides_of_a_conditional_branch_are_found() {
    let r = analyze(
        &cart(
            Some(reset_to(0x2200)),
            &[
                (0x2200, &[0x32, 0x10, 0xE6, 0x0D, 0xF1, 0xFF]),
                (0x2210, LOOP),
            ],
        ),
        Config::default(),
    );
    clean(&r);
    assert!(r.found(0x2204));
    assert!(r.found(0x2210));
}

#[test]
fn a_bounded_jump_table_excludes_the_word_after_it() {
    let r = analyze(&jump_table(3), Config::default());
    clean(&r);
    for t in [0x2500, 0x2510, 0x2520, 0x2220] {
        assert!(r.found(t), "{t:x}");
        assert!(t == 0x2220 || r.entries.contains(&t));
    }
    assert!(!r.found(0x2530), "the word after the table is not a target");
    assert!(!r.entries.contains(&0x2530));
    assert!(r.stats.bounded > 0, "the compare bounds the index");
}

fn jump_table(bound: u8) -> Vec<u8> {
    cart(
        Some(reset_to(0x2200)),
        &[
            (
                0x2200,
                &[
                    0xB1, 0x00, 0x32, bound, 0xE5, 0x1B, 0xCF, 0x00, 0xC5, 0x00, 0x24, 0xCF, 0x01,
                    0xCF, 0xE4, 0xCF, 0xC1, 0xF4,
                ],
            ),
            (0x2220, LOOP),
            (0x2400, &[0x00, 0x25, 0x10, 0x25, 0x20, 0x25, 0x30, 0x25]),
            (0x2500, LOOP),
            (0x2510, LOOP),
            (0x2520, LOOP),
            (0x2530, LOOP),
        ],
    )
}

#[test]
fn a_table_without_a_propagated_index_bound_is_left_open() {
    let r = analyze(&jump_table(33), Config::default());
    assert!(!r.found(0x2500) && !r.entries.contains(&0x2500));
    assert!(
        r.stop_report().contains("miss 002211 "),
        "{}",
        r.stop_report()
    );
}

#[test]
fn discovery_names_an_exhausted_step_budget() {
    let rom = cart(Some(reset_to(0x2200)), &[(0x2200, LOOP)]);
    let r = analyze(
        &rom,
        Config {
            budget: 1,
            ..Config::default()
        },
    );
    assert!(r.stats.truncated);
    assert_eq!(r.stats.steps, 1);
    assert!(
        r.stop_report().contains("step budget"),
        "{}",
        r.stop_report()
    );
}

#[test]
fn discovery_names_a_round_limit_before_ram_code_converges() {
    let rom = cart(
        Some(reset_to(0x2200)),
        &[(
            0x2200,
            &[0xC5, 0, 0x18, 0xB5, 0xF8, 0xF2, 0xF9, 0xF5, 0xF1, 0xFF],
        )],
    );
    let r = analyze(
        &rom,
        Config {
            rounds: 1,
            ..Config::default()
        },
    );
    assert_eq!(r.stats.rounds, 1);
    assert!(r.stats.truncated);
    assert!(
        r.stop_report().contains("round limit"),
        "{}",
        r.stop_report()
    );
}

#[test]
fn bios_calls_are_hle_boundaries_that_return_to_the_caller() {
    let r = analyze(
        &cart(
            Some(reset_to(0x2200)),
            &[(0x2200, &[0xFC, 0x48, 0xF2, 0xFC, 0xE1, 0xF1, 0xFF])],
        ),
        Config::default(),
    );
    clean(&r);
    assert!(r.found(0x2202), "after INT [48h]");
    assert!(r.found(0x2205), "after CARL into the BIOS");
    assert_eq!(
        r.bios_calls.iter().copied().collect::<Vec<_>>(),
        [0x2200, 0x2202]
    );
    assert!(r.bios_exits.contains(&0x0400));
    assert!(r.instructions.keys().all(|l| l.physical() >= 0x1000));
}

#[test]
fn code_stored_to_ram_is_found_with_its_bytes() {
    let r = analyze(
        &cart(
            Some(reset_to(0x2200)),
            &[(
                0x2200,
                &[0xC5, 0x00, 0x18, 0xB5, 0xF8, 0xF2, 0xF9, 0xF5, 0xF1, 0xFF],
            )],
        ),
        Config::default(),
    );
    clean(&r);
    assert!(
        r.instructions
            .keys()
            .any(|l| l.addr == 0x1800 && l.src == CodeSrc::Ram { bytes: vec![0xF8] }),
        "{:?}",
        r.instructions.keys().collect::<Vec<_>>()
    );
    assert!(r.found(0x2208), "the call into RAM returns");
}

#[test]
fn a_jump_nothing_resolves_is_a_miss_in_the_stop_report() {
    let mut v = reset_to(0x2200);
    v[1] = [0xF3, 0xF6, 0x5E, 0xFF, 0xFF, 0xFF];
    let r = analyze(&cart(Some(v), &[(0x2200, &[0xF4])]), Config::default());
    assert_eq!(r.count(&[UnresolvedKind::Jump]), 1, "{}", r.stop_report());
    assert_eq!(r.count(&[UnresolvedKind::Bank]), 1, "{}", r.stop_report());
    assert_eq!(r.unresolved.len(), 2, "{}", r.stop_report());
    let report = r.stop_report();
    assert!(
        report.contains("miss 002200 phys 002200 bank 00 rom Jump"),
        "{report}"
    );
    assert!(report.contains("miss 002108 "), "{report}");
    assert!(!r.found(0x8000) && !r.found(0x1_0000));
}

fn analyze(rom: &[u8], config: Config) -> Report {
    relift_discover::engine::agenda::check_order(
        || discover(rom, config),
        |a, b| {
            assert_eq!(a.instructions, b.instructions);
            assert_eq!(a.unresolved, b.unresolved);
        },
    )
}
