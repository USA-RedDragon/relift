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
    let l = program::lift(&r.bytes, [0; 32]);
    assert!(l.unlifted.is_empty());
    assert_eq!(l.code.instructions, r.instructions.len());
    assert_eq!(l.entries.instructions, 2);
    let c: String = l.code.output.files.iter().map(|f| f.text.clone()).collect();
    assert!(c.contains("odyssey2_400"), "{c}");
    assert!(c.contains("rl_unit_odyssey2_code"));
}

#[test]
fn the_program_file_names_the_units_the_board_and_the_blobs() {
    let img = image();
    let r = analyze(&img, &[], Config::default());
    let l = program::lift(&r.bytes, [0; 32]);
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
        "&rl_unit_odyssey2_code",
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
