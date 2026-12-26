//! Discovery of the C-BIOS MSX1 main ROM relift ships, from its reset and
//! the frame interrupt, into the INIT routine of a synthetic `AB`
//! cartridge in slot 1: a plain 16 KiB board at 0x4000 and a 32 KiB Konami
//! board whose INIT runs code in two banks it maps at 0x6000.

use relift_sms_analyze::{CodeSrc, Config, Report, analyze_with_bios};
use relift_sms_formats::MapperKind;
use relift_sms_formats::bios::CBIOS_MSX1;

fn hex(s: &str) -> Vec<u8> {
    let s: String = s.chars().filter(char::is_ascii_hexdigit).collect();
    (0..s.len() / 2)
        .map(|k| u8::from_str_radix(&s[2 * k..2 * k + 2], 16).expect("hex"))
        .collect()
}

fn image(size: usize, parts: &[(usize, &str)]) -> Vec<u8> {
    let mut out = vec![0xFF; size];
    for (at, h) in parts {
        let b = hex(h);
        out[*at..*at + b.len()].copy_from_slice(&b);
    }
    out
}

/// The plain cartridge: INIT at 0x4010 changes the backdrop colour every
/// frame and counts frames at 0xE000.
fn plain() -> Vec<u8> {
    image(
        0x4000,
        &[
            (0x0000, "4142 1040 0000 0000 0000 0000 0000 0000"),
            (0x0010, "FB 76 3A00E0 3C 3200E0 D399 3E87 D399 18EF"),
        ],
    )
}

/// The Konami cartridge: INIT maps bank 2, then bank 3, at 0x6000 and
/// calls each.
fn konami() -> Vec<u8> {
    image(
        0x8000,
        &[
            (0x0000, "4142 1040 0000 0000 0000 0000 0000 0000"),
            (0x0010, "FB 76 3E02 320060 CD0060 3E03 320060 CD0060 18EC"),
            (0x4000, "3A01E0 3C 3201E0 C9"),
            (0x6000, "3A02E0 3C 3202E0 D399 3E87 D399 C9"),
        ],
    )
}

fn analyze(rom: &[u8], mapper: MapperKind) -> Report {
    analyze_with_bios(rom, CBIOS_MSX1.bytes, Config::msx1(mapper))
}

fn units(rep: &Report) -> Vec<(u16, u32)> {
    let mut v: Vec<(u16, u32)> = rep
        .instructions
        .keys()
        .filter_map(|l| match l.src {
            CodeSrc::Cart { unit } => Some((l.addr, unit)),
            _ => None,
        })
        .collect();
    v.sort_unstable();
    v
}

#[test]
fn discovery_runs_the_c_bios_into_a_plain_cartridges_init() {
    let rep = analyze(&plain(), MapperKind::None);
    let cart = units(&rep);
    assert!(cart.contains(&(0x4010, 0)), "{cart:?}");
    assert!(cart.contains(&(0x401F, 0)), "{cart:?}");
    let bios = rep
        .instructions
        .keys()
        .filter(|l| l.src == CodeSrc::Bios)
        .count();
    assert!(bios > 500, "{bios} BIOS instructions");
    assert!(!rep.stats.truncated);
}

#[test]
fn discovery_follows_konami_bank_writes_into_the_banks_they_map() {
    let rep = analyze(&konami(), MapperKind::Konami);
    let cart = units(&rep);
    assert!(cart.contains(&(0x6000, 2)), "{cart:?}");
    assert!(cart.contains(&(0x6000, 3)), "{cart:?}");
    assert!(!rep.stats.truncated);
}

#[test]
#[ignore]
fn dump_plain() {
    let rep = analyze(&plain(), MapperKind::None);
    for (l, k) in &rep.unresolved {
        println!("U {:04x} {:?} {:?}", l.addr, l.src, k);
    }
    for l in rep.instructions.keys() {
        if matches!(l.src, CodeSrc::Ram { .. }) {
            println!("R {:04x} {:?}", l.addr, l.src);
        }
    }
    println!("entries {:?}", rep.entries);
}

#[test]
fn in_a_reads_the_power_on_slots_with_unknown_a() {
    let bios = image(
        0x8000,
        &[
            (0, "DBA8 FEE4 C21000 C32000"),
            (0x10, "76 18FD"),
            (0x20, "76 18FD"),
        ],
    );
    let rep = analyze_with_bios(&[], &bios, Config::msx1(MapperKind::None));
    let loc = |addr| relift_sms_analyze::Loc {
        addr,
        src: CodeSrc::Bios,
    };
    assert!(rep.instructions.contains_key(&loc(0x20)));
    assert!(!rep.instructions.contains_key(&loc(0x10)));
}

#[test]
fn out_c_with_unknown_b_keeps_existing_slot_discovery_behavior() {
    let bios = image(0x8000, &[(0, "0EA8 3EFF ED79 76 18FD")]);
    let rep = analyze_with_bios(&[], &bios, Config::msx1(MapperKind::None));
    assert!(rep.instructions.contains_key(&relift_sms_analyze::Loc {
        addr: 6,
        src: CodeSrc::Bios,
    }));
}

#[test]
fn discovery_reaches_the_scc_cartridge_after_slot_selection() {
    let scc = image(
        0x8000,
        &[
            (0x0000, "4142 1040 0000 0000 0000 0000 0000 0000"),
            (
                0x0010,
                "DBA8 E6CF F610 D3A8 3E3F 320090 210098 0610 3E7F 77 23 10FC 0610 3E80 77 23 10FC 3E0F 328A98 3E01 328F98 3EFF 328098 AF 328198 FB 76 3A00E0 3C 3200E0 D399 3E87 D399 18EE",
            ),
        ],
    );
    let rep = analyze(&scc, MapperKind::KonamiScc);
    assert!(!rep.stats.truncated, "{:?}", rep.stats);
    let cart = units(&rep);
    assert!(cart.contains(&(0x4010, 0)), "{cart:?}");
    assert!(cart.contains(&(0x4049, 0)), "{cart:?}");
    let bios = |r: &Report| -> std::collections::BTreeSet<u16> {
        r.instructions
            .keys()
            .filter(|l| l.src == CodeSrc::Bios)
            .map(|l| l.addr)
            .collect()
    };
    let plain = bios(&analyze(&plain(), MapperKind::None));
    let missing: Vec<u16> = plain.difference(&bios(&rep)).copied().collect();
    assert!(missing.is_empty(), "missing BIOS addresses: {missing:x?}");
}

#[test]
fn jump_using_an_untracked_port_read_remains_open() {
    use relift_sms_analyze::{Loc, UnresolvedKind};

    let bios = image(0x8000, &[(0, "DBA9 67 2E00 E9")]);
    let report = analyze_with_bios(&[], &bios, Config::msx1(MapperKind::None));
    let jump = Loc {
        addr: 0x0005,
        src: CodeSrc::Bios,
    };
    assert!(
        report
            .unresolved
            .get(&jump)
            .is_some_and(|kinds| kinds.contains(&UnresolvedKind::Jump)),
        "{:?}",
        report.unresolved
    );
}
