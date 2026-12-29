//! Discovery on synthetic cartridges built here (hand-assembled
//! TLCS-900/H), never game data: the entry, a user vector stored to
//! 0x6FCC, a BIOS call through the system call table, a bounded jump table,
//! code copied to work RAM and a jump nothing resolves.

use relift_ngp_analyze::{CodeSrc, Config, Loc, UnresolvedKind, analyze as discover};

const START: u32 = 0x20_0040;

fn cart(code: &[(u32, &[u8])]) -> Vec<u8> {
    let mut rom = vec![0xFFu8; 0x8_0000];
    rom[..28].copy_from_slice(b" LICENSED BY SNK CORPORATION");
    rom[0x1C..0x20].copy_from_slice(&START.to_le_bytes());
    rom[0x23] = 0x10;
    for (at, bytes) in code {
        let o = (at - 0x20_0000) as usize;
        rom[o..o + bytes.len()].copy_from_slice(bytes);
    }
    rom
}

fn found(r: &relift_ngp_analyze::Report, a: u32) -> bool {
    r.instructions.contains_key(&Loc::rom(a))
}

#[test]
fn a_user_vector_stored_to_ram_becomes_a_root_and_bios_calls_return() {
    let rom = cart(&[
        (
            START,
            &[
                0x40, 0x00, 0x01, 0x20, 0x00, 0xF1, 0xCC, 0x6F, 0x60, 0xC7, 0x31, 0xAA, 0xF9, 0x68,
                0xFE,
            ],
        ),
        (0x20_0100, &[0x07]),
    ]);
    let r = analyze(&rom, Config::default());
    assert!(r.unresolved.is_empty(), "{:?}", r.unresolved);
    assert!(
        found(&r, START + 13),
        "the instruction after SWI 1 is reached"
    );
    assert!(
        found(&r, 0x20_0100),
        "the handler stored to the VBlank vector is a root"
    );
    assert_eq!(
        r.vectors[&0x6FCC].iter().copied().collect::<Vec<_>>(),
        [0x20_0100]
    );
    assert!(
        r.bios_exits.iter().any(|a| *a >= 0xFF_0000),
        "{:x?}",
        r.bios_exits
    );
}

#[test]
fn a_bounded_jump_table_gives_every_target_and_nothing_past_its_end() {
    let rom = cart(&[
        (
            START,
            &[
                0xC1, 0x00, 0x40, 0x21, 0xC9, 0xCF, 0x03, 0x6F, 0x0F, 0xC9, 0xEE, 0x02, 0x44, 0x00,
                0x02, 0x20, 0x00, 0xE3, 0x03, 0xF0, 0xE0, 0x24, 0xB4, 0xD8, 0x68, 0xFE,
            ],
        ),
        (
            0x20_0200,
            &[
                0x00, 0x03, 0x20, 0x00, 0x10, 0x03, 0x20, 0x00, 0x20, 0x03, 0x20, 0x00,
            ],
        ),
        (0x20_0300, &[0x68, 0xFE]),
        (0x20_0310, &[0x68, 0xFE]),
        (0x20_0320, &[0x68, 0xFE]),
    ]);
    let r = analyze(&rom, Config::default());
    for t in [0x20_0300, 0x20_0310, 0x20_0320] {
        assert!(found(&r, t), "{t:x}: {:?}", r.unresolved);
    }
    assert!(r.unresolved.is_empty(), "{:?}", r.unresolved);
    assert!(r.stats.bounded > 0);
}

#[test]
fn code_copied_to_work_ram_is_found_with_its_bytes() {
    let rom = cart(&[
        (
            START,
            &[
                0x43, 0x00, 0x01, 0x20, 0x00, 0x42, 0x00, 0x60, 0x00, 0x00, 0x31, 0x03, 0x00, 0x83,
                0x11, 0x1D, 0x00, 0x60, 0x00, 0x68, 0xFE,
            ],
        ),
        (0x20_0100, &[0x00, 0x00, 0x0E]),
    ]);
    let r = analyze(&rom, Config::default());
    let ram: Vec<&Loc> = r
        .instructions
        .keys()
        .filter(|l| matches!(l.src, CodeSrc::Ram { .. }))
        .collect();
    assert!(
        ram.iter()
            .any(|l| l.addr == 0x6000 && l.src == CodeSrc::Ram { bytes: vec![0x00] }),
        "{ram:?} {:?}",
        r.unresolved
    );
    assert!(ram.iter().any(|l| l.addr == 0x6002), "{ram:?}");
    assert!(found(&r, START + 19), "the call into RAM returns");
}

#[test]
fn a_jump_through_an_unknown_register_is_reported() {
    let rom = cart(&[(START, &[0xB3, 0xD8])]);
    let r = analyze(&rom, Config::default());
    assert_eq!(r.count(&[UnresolvedKind::Jump]), 1, "{:?}", r.unresolved);
}

#[test]
fn a_later_store_replays_the_reader_that_jumped_through_ram() {
    let writer = 0x20_0100;
    let target = 0x20_0200;
    let rom = cart(&[
        (START, &[0xE1, 0x00, 0x40, 0x24, 0xB4, 0xD8]),
        (
            writer,
            &[0x40, 0x00, 0x02, 0x20, 0x00, 0xF1, 0x00, 0x40, 0x60, 0x07],
        ),
        (target, &[0x68, 0xFE]),
    ]);
    let r = relift_ngp_analyze::analyze_from(&rom, &[START, writer], Config::default());
    assert!(found(&r, target), "{r:?}");
}

fn analyze(rom: &[u8], config: Config) -> relift_ngp_analyze::Report {
    relift_discover::engine::agenda::check_order(
        || discover(rom, config),
        |a, b| {
            assert_eq!(a.instructions, b.instructions);
            assert_eq!(a.unresolved, b.unresolved);
        },
    )
}

#[test]
fn signed_table_offsets_wrap_at_the_cartridge_address_width() {
    use relift_ngp_analyze::Abs;
    let offsets = Abs::T.masked(0xff).sext(0xff, 0xff_ffff);
    let addresses = Abs::K(0x40).add(&offsets, 0xff_ffff);
    assert_eq!(addresses.small_range(255), None);
    let expected = (0..256).map(|i| (0xff_ffc0 + i) & 0xff_ffff).collect();
    assert_eq!(addresses.small_range(256), Some(expected));
}

#[test]
fn a_two_value_compare_partitions_both_sides() {
    let code = [
        0xC1, 0x00, 0x40, 0x21, 0xC9, 0xCF, 0x02, 0x6F, 0x02, 0x68, 0xFE, 0x68, 0xFE,
    ];
    let r = analyze(&cart(&[(START, &code)]), Config::default());
    assert!(found(&r, START + 9));
    assert!(found(&r, START + 11));
    assert!(r.stats.bounded > 0);
}

#[test]
fn a_known_byte_below_the_limit_excludes_the_high_branch() {
    let code = [
        0x21, 0x01, 0xC9, 0xCF, 0x03, 0x6F, 0x02, 0x68, 0xFE, 0x68, 0xFE,
    ];
    let r = analyze(&cart(&[(START, &code)]), Config::default());
    assert!(found(&r, START + 7));
    assert!(!found(&r, START + 9));
}
