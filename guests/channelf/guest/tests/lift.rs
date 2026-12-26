//! Lifting a synthetic console's code into units and the program file.

use relift_channelf::program::{self, Entry, Program};
use relift_channelf_analyze::{Config, Image, analyze};
use relift_channelf_formats::Board;

fn image() -> Image {
    let mut bios = vec![0xFFu8; 0x800];
    bios[..4].copy_from_slice(&[0x1A, 0x29, 0x08, 0x02]);
    let mut rom = vec![0x55, 0x2B, 0x20, 0x40, 0xB1, 0x28, 0x08, 0x0B, 0x90, 0xF9];
    rom.extend_from_slice(&[0x70, 0x1C]);
    rom.resize(0x800, 0xFF);
    Image::new(Some(&bios), &rom, Board::Ram3853)
}

#[test]
fn every_instruction_found_is_lifted_into_the_code_unit() {
    let img = image();
    let r = analyze(&img, &[], Config::default());
    assert!(r.complete(), "{:?}", r.unresolved);
    let l = program::lift(&img, &r.code, &r.switches, [0; 32]);
    assert!(l.unlifted.is_empty());
    assert_eq!(l.code.len(), 1);
    assert_eq!(l.code[0].instructions, r.code.len());
    assert_eq!(l.entries.instructions, 1);
    let c: String = l.code[0]
        .output
        .files
        .iter()
        .map(|f| f.text.clone())
        .collect();
    assert!(c.contains("channelf_0802"), "{c}");
    assert!(c.contains("rl_unit_channelf_code"));
}

#[test]
fn the_program_file_names_the_units_the_board_and_the_blobs() {
    let img = image();
    let r = analyze(&img, &[], Config::default());
    let l = program::lift(&img, &r.code, &r.switches, [0; 32]);
    let p = program::program_c(
        &Program {
            title: "synthetic",
            board: Board::Ram3853,
            pal: false,
            entry: Entry::Main,
        },
        &l,
    );
    for s in [
        "&rl_unit_channelf_entries",
        "&rl_unit_channelf_code",
        "CHANNELF_BOARD_RAM3853",
        "CHANNELF_NTSC",
        "rl_channelf_main",
    ] {
        assert!(p.contains(s), "{s}: {p}");
    }
    let rom = program::rom_c(&[0; 0x800], &[0x55; 16]);
    assert!(rom.contains("rl_channelf_bios_len = 2048u"));
    assert!(rom.contains("rl_channelf_rom_len = 16u"));
}

#[test]
fn the_multicart_banks_are_units_of_their_own_given_by_bank() {
    let mut bios = vec![0xFFu8; 0x800];
    bios[..4].copy_from_slice(&[0x1A, 0x29, 0x08, 0x02]);
    let mut rom: Vec<u8> = [0x90u8, 0xFF]
        .iter()
        .copied()
        .cycle()
        .take(0x4_0000)
        .collect();
    rom[..9].copy_from_slice(&[0x55, 0x2B, 0x2A, 0x30, 0x00, 0x20, 0x01, 0x17, 0x2B]);
    rom[0x2008..0x200A].copy_from_slice(&[0x90, 0xFF]);
    let img = Image::new(Some(&bios), &rom, Board::Multi);
    let r = analyze(&img, &[], Config::default());
    assert!(r.complete(), "{:?}", r.unresolved);
    let l = program::lift(&img, &r.code, &r.switches, [0; 32]);
    let dirs: Vec<&str> = l.code.iter().map(|u| u.dir.as_str()).collect();
    assert_eq!(dirs, vec!["bank0", "bank1", "code"]);
    let bank0: String = l.code[0]
        .output
        .files
        .iter()
        .map(|f| f.text.clone())
        .collect();
    assert!(bank0.contains("RL_JUMP"), "{bank0}");
    let p = program::program_c(
        &Program {
            title: "synthetic",
            board: Board::Multi,
            pal: false,
            entry: Entry::Main,
        },
        &l,
    );
    for s in [
        "{0u, &rl_unit_channelf_bank0}",
        "{1u, &rl_unit_channelf_bank1}",
        "&rl_unit_channelf_code,",
        "units, 2u, banked, 2u",
    ] {
        assert!(p.contains(s), "{s}: {p}");
    }
}

#[test]
fn banks_with_the_same_code_share_one_unit() {
    let mut bios = vec![0xFFu8; 0x800];
    bios[..4].copy_from_slice(&[0x1A, 0x29, 0x08, 0x02]);
    let mut rom: Vec<u8> = [0x90u8, 0xFF]
        .iter()
        .copied()
        .cycle()
        .take(0x4_0000)
        .collect();
    rom[..12].copy_from_slice(&[
        0x55, 0x2B, 0x2A, 0x28, 0x00, 0x16, 0x2A, 0x30, 0x00, 0x17, 0x2B, 0x2B,
    ]);
    let img = Image::new(Some(&bios), &rom, Board::Multi);
    let r = analyze(&img, &[], Config::default());
    assert!(r.complete(), "{:?}", r.unresolved);
    let l = program::lift(&img, &r.code, &r.switches, [0; 32]);
    let dirs: Vec<&str> = l.code.iter().map(|u| u.dir.as_str()).collect();
    assert_eq!(dirs, vec!["bank0", "bank1", "code"]);
    assert_eq!(l.code[1].sources.len(), 63);
    assert_eq!(l.code[1].sources[0], 1);
    let p = program::program_c(
        &Program {
            title: "synthetic",
            board: Board::Multi,
            pal: false,
            entry: Entry::Main,
        },
        &l,
    );
    for s in [
        "{0u, &rl_unit_channelf_bank0}",
        "{1u, &rl_unit_channelf_bank1}",
        "{63u, &rl_unit_channelf_bank1}",
        "units, 2u, banked, 64u",
    ] {
        assert!(p.contains(s), "{s}: {p}");
    }
}
