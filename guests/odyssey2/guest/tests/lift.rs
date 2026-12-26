//! Lifting a synthetic console's code into units and the program file.

use relift_odyssey2::program::{self, Entry, Program};
use relift_odyssey2_analyze::{Config, Image, analyze};
use relift_odyssey2_formats::Board;

fn image() -> Image {
    let mut bios = vec![0u8; 0x400];
    bios[..2].copy_from_slice(&[0x84, 0x00]);
    bios[3] = 0x93;
    bios[7] = 0x93;
    let mut rom = vec![0xFFu8; 0x800];
    rom[..6].copy_from_slice(&[0x23, 0x40, 0x99, 0xFC, 0x84, 0x04]);
    Image::new(Some(&bios), &rom, Board::Standard)
}

#[test]
fn every_instruction_found_is_lifted_into_the_code_unit() {
    let img = image();
    let r = analyze(&img, &[], Config::default());
    assert!(r.complete(), "{:?}", r.unresolved);
    let l = program::lift(&r.code, &r.switches, [0; 32]);
    assert!(l.unlifted.is_empty());
    assert_eq!(
        l.code.iter().map(|u| u.instructions).sum::<usize>(),
        r.code.len()
    );
    assert_eq!(l.entries.instructions, 2);
    let c: String = l
        .code
        .iter()
        .flat_map(|u| u.output.files.iter().map(|f| f.text.clone()))
        .collect();
    assert!(c.contains("odyssey2_page0_400"), "{c}");
    assert!(c.contains("rl_unit_odyssey2_page0"));
    assert!(c.contains("rl_unit_odyssey2_bios"));
}

#[test]
fn a_page_switch_falls_through_by_dispatch() {
    let img = image();
    let r = analyze(&img, &[], Config::default());
    let l = program::lift(&r.code, &r.switches, [0; 32]);
    assert!(!r.switches.is_empty());
    let c: String = l
        .code
        .iter()
        .flat_map(|u| u.output.files.iter().map(|f| f.text.clone()))
        .collect();
    assert!(c.contains("RL_JUMP"), "{c}");
}

#[test]
fn the_program_file_names_the_units_the_board_and_the_blobs() {
    let img = image();
    let r = analyze(&img, &[], Config::default());
    let l = program::lift(&r.code, &r.switches, [0; 32]);
    let p = program::program_c(
        &Program {
            title: "synthetic",
            board: Board::Latch16k,
            pal: true,
            entry: Entry::Main,
        },
        &l,
    );
    for s in [
        "&rl_unit_odyssey2_entries",
        "{O2_SRC_BIOS, &rl_unit_odyssey2_bios}",
        "{0u, &rl_unit_odyssey2_page0}",
        "O2_BOARD_LATCH16K",
        "O2_PAL",
        "rl_odyssey2_charset",
        "rl_odyssey2_main",
    ] {
        assert!(p.contains(s), "{s}: {p}");
    }
    let rom = program::rom_c(&[0; 0x400], &[0; 0x200], &[0x55; 16]);
    assert!(rom.contains("rl_odyssey2_bios_len = 1024u"));
    assert!(rom.contains("rl_odyssey2_rom_len = 16u"));
    assert!(rom.contains("rl_odyssey2_charset"));
}

#[test]
fn pages_with_the_same_code_share_one_unit() {
    let mut rom = vec![0xFFu8; 0x2000];
    rom[0x1800..0x1803].copy_from_slice(&[0x39, 0x84, 0x04]);
    for p in 0..3 {
        rom[p * 0x800 + 4..p * 0x800 + 6].copy_from_slice(&[0x84, 0x04]);
    }
    let mut bios = vec![0u8; 0x400];
    bios[..2].copy_from_slice(&[0x84, 0x00]);
    bios[3] = 0x93;
    bios[7] = 0x93;
    let img = Image::new(Some(&bios), &rom, Board::Standard);
    let r = analyze(&img, &[], Config::default());
    assert!(r.complete(), "{:?}", r.unresolved);
    let l = program::lift(&r.code, &r.switches, [0; 32]);
    let dirs: Vec<&str> = l.code.iter().map(|u| u.dir.as_str()).collect();
    assert_eq!(dirs, vec!["page0", "page3", "bios"]);
    assert_eq!(l.code[0].sources, vec![0, 1, 2]);
    let p = program::program_c(
        &Program {
            title: "synthetic",
            board: Board::Standard,
            pal: false,
            entry: Entry::Main,
        },
        &l,
    );
    for s in [
        "{0u, &rl_unit_odyssey2_page0}",
        "{1u, &rl_unit_odyssey2_page0}",
        "{2u, &rl_unit_odyssey2_page0}",
        "{3u, &rl_unit_odyssey2_page3}",
        "paged, 5u }",
    ] {
        assert!(p.contains(s), "{s}: {p}");
    }
}
