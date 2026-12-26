//! Lifting synthetic Commodore 64 images' discovered code into units and the
//! program tables.

use relift_c64::program::{self, Entry, Program, UnitTag, banked, base};
use relift_c64_analyze::{
    Config, Image, SRC_BASIC, SRC_KERNAL, SRC_RAM, SRC_ROMH, SRC_ROML, analyze,
};
use relift_c64_formats::Prg;

const ROM: usize = 0x2000;

fn put(rom: &mut [u8], base: u16, addr: u16, bytes: &[u8]) {
    let off = usize::from(addr - base);
    rom[off..off + bytes.len()].copy_from_slice(bytes);
}

fn kernal() -> Vec<u8> {
    let mut rom = vec![0x40u8; ROM];
    put(
        &mut rom,
        0xE000,
        0xE000,
        &[
            0xA9, 0x2F, 0x85, 0x00, 0xA9, 0x37, 0x85, 0x01, 0x20, 0x00, 0xA0, 0x4C, 0x00, 0xC0,
        ],
    );
    put(
        &mut rom,
        0xE000,
        0xFFFA,
        &[0x50, 0xE0, 0x00, 0xE0, 0x60, 0xE0],
    );
    rom
}

fn basic() -> Vec<u8> {
    let mut rom = vec![0xEAu8; ROM];
    put(&mut rom, 0xA000, 0xA000, &[0xE8, 0x60]);
    rom
}

fn image() -> Image {
    let mut ram = vec![0x00, 0xC0];
    ram.extend_from_slice(&[0xA9, 0x00, 0x8D, 0x20, 0xD0, 0x60]);
    Image::new()
        .with_kernal(&kernal())
        .with_basic(&basic())
        .with_prg(&Prg::parse(&ram).expect("a program"))
}

#[test]
fn every_instruction_found_is_lifted_into_the_unit_of_its_source() {
    let img = image();
    let r = analyze(&img, &[], Config::default());
    assert!(r.complete(), "{:?}", r.unresolved);
    let l = program::lift(&r.code, [0; 32], false);
    assert!(l.unlifted.is_empty(), "{:?}", l.unlifted);
    let n: usize = l.code.iter().map(|u| u.instructions).sum();
    assert_eq!(n, r.code.len());
    let tags: Vec<UnitTag> = l.code.iter().map(|u| u.tag).collect();
    for s in [SRC_RAM, SRC_BASIC, SRC_KERNAL] {
        assert!(tags.contains(&UnitTag::Code(s)), "{s}");
    }
    assert_eq!(l.entries.instructions, 3);
    let c: String = l
        .code
        .iter()
        .flat_map(|u| u.output.files.iter().map(|f| f.text.clone()))
        .collect();
    for s in [
        "c64_kernal_e000",
        "c64_basic_a000",
        "c64_ram_c000",
        "rl_unit_c64_kernal",
        "rl_unit_c64_basic",
        "rl_unit_c64_ram",
    ] {
        assert!(c.contains(s), "{s}");
    }
}

#[test]
fn a_cartridge_lifts_into_roml_and_romh_units() {
    let mut low = vec![0xEAu8; ROM];
    put(&mut low, 0x8000, 0x8000, &[0x09, 0x80, 0x09, 0x80]);
    put(&mut low, 0x8000, 0x8004, &[0xC3, 0xC2, 0xCD, 0x38, 0x30]);
    put(&mut low, 0x8000, 0x8009, &[0x4C, 0x00, 0xA0]);
    let high = [0x60u8; ROM];
    let img = Image::new().with_cart_parts(Some(&low), Some(&high), false, false);
    let r = analyze(&img, &[], Config::default());
    let l = program::lift(&r.code, [0; 32], false);
    assert!(l.unlifted.is_empty(), "{:?}", l.unlifted);
    let tags: Vec<UnitTag> = l.code.iter().map(|u| u.tag).collect();
    assert_eq!(tags, vec![UnitTag::Code(SRC_ROML), UnitTag::Code(SRC_ROMH)]);
}

#[test]
fn the_entry_unit_holds_the_three_interrupt_blocks() {
    let l = program::lift(&Default::default(), [0; 32], false);
    assert!(l.code.is_empty());
    assert_eq!(l.entries.tag, UnitTag::Entries);
    assert_eq!(l.entries.instructions, 3);
    assert_eq!(l.entries.symbol, "rl_unit_c64_entries");
}

#[test]
fn the_banked_sources_are_keyed_by_the_offset_from_their_base() {
    assert!(banked(SRC_KERNAL) && banked(SRC_BASIC) && banked(SRC_ROML) && banked(SRC_ROMH));
    assert!(!banked(SRC_RAM));
    assert_eq!(base(SRC_KERNAL, false), 0xE000);
    assert_eq!(base(SRC_BASIC, false), 0xA000);
    assert_eq!(base(SRC_ROML, false), 0x8000);
    assert_eq!(base(SRC_ROMH, false), 0xA000);
    assert_eq!(base(SRC_ROMH, true), 0xE000);
}

#[test]
fn the_program_file_names_the_units_and_their_sources() {
    let img = image();
    let r = analyze(&img, &[], Config::default());
    let l = program::lift(&r.code, [0; 32], false);
    let p = program::program_c(
        &Program {
            title: "synthetic",
            entry: Entry::Main,
            ultimax: false,
        },
        &l,
    );
    for s in [
        "&rl_unit_c64_entries",
        "&rl_unit_c64_ram",
        "{RL_C64_SRC_KERNAL, 0xE000u, &rl_unit_c64_kernal}",
        "{RL_C64_SRC_BASIC, 0xA000u, &rl_unit_c64_basic}",
        "rl_c64_guest_unit_count = 2u",
        "rl_c64_guest_banked_count = 2u",
        "\"synthetic\"",
    ] {
        assert!(p.contains(s), "{s}\n{p}");
    }
}

#[test]
fn the_guest_map_matches_the_analysis_map() {
    for ultimax in [false, true] {
        assert_eq!(
            format!("{:?}", relift_c64::io_map(ultimax)),
            format!("{:?}", relift_c64_analyze::io_map(ultimax))
        );
    }
    assert_eq!(relift_c64::VARIANT, relift_cpu_mos6502::Variant::Mos6510);
    assert_eq!(relift_c64::VARIANT.io_port(), Some([0, 1]));
}
