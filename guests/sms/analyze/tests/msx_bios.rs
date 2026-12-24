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
