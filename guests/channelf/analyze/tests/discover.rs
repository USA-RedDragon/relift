//! Discovery on synthetic F8 programs assembled here.

use relift_channelf_analyze::{CART_ENTRY, Config, Image, Miss, analyze};
use relift_channelf_formats::Board;

fn cart(code: &[u8]) -> Vec<u8> {
    let mut rom = vec![0x55, 0x2B];
    rom.extend_from_slice(code);
    rom.resize(0x800, 0xFF);
    rom
}

fn at(rom: &mut [u8], addr: u16, bytes: &[u8]) {
    let o = usize::from(addr - 0x800);
    rom[o..o + bytes.len()].copy_from_slice(bytes);
}

#[test]
fn the_bios_reset_reaches_the_cartridge_entry() {
    let mut bios = vec![0xFFu8; 0x800];
    bios[..4].copy_from_slice(&[0x1A, 0x29, 0x08, 0x02]);
    let rom = cart(&[0x20, 0x40, 0xB1, 0x90, 0xFC]);
    let r = analyze(
        &Image::new(Some(&bios), &rom, Board::Rom),
        &[],
        Config::default(),
    );
    assert!(r.complete(), "{:?}", r.unresolved);
    let found: Vec<u16> = r.instructions.keys().copied().collect();
    assert_eq!(found, vec![0x0000, 0x0001, 0x0802, 0x0804, 0x0805]);
}

#[test]
fn a_call_returns_to_the_caller_and_a_jump_table_gives_its_targets() {
    let mut rom = cart(&[
        0x28, 0x09, 0x00, 0x2A, 0x09, 0x80, 0x16, 0x06, 0x16, 0x07, 0x0D,
    ]);
    at(&mut rom, 0x0900, &[0x20, 0x01, 0x1C]);
    at(&mut rom, 0x0980, &[0x0A, 0x00]);
    at(&mut rom, 0x0A00, &[0x90, 0xFF]);
    let r = analyze(&Image::new(None, &rom, Board::Rom), &[], Config::default());
    assert!(r.complete(), "{:?}", r.unresolved);
    for a in [CART_ENTRY, 0x0805, 0x080C, 0x0900, 0x0902, 0x0A00] {
        assert!(r.instructions.contains_key(&a), "{a:04x}");
    }
    assert!(r.returns.contains(&0x0805));
}

#[test]
fn a_jump_through_an_unknown_value_is_reported_not_guessed() {
    let rom = cart(&[0xA4, 0x07, 0x0D]);
    let r = analyze(&Image::new(None, &rom, Board::Rom), &[], Config::default());
    assert!(!r.complete());
    assert_eq!(
        r.unresolved
            .get(&0x0804)
            .map(|s| s.iter().copied().collect::<Vec<_>>()),
        Some(vec![Miss::Computed])
    );
}

#[test]
fn a_jump_into_ram_is_reported() {
    let rom = cart(&[0x29, 0x28, 0x00]);
    let r = analyze(
        &Image::new(None, &rom, Board::Ram3853),
        &[],
        Config::default(),
    );
    assert_eq!(
        r.unresolved
            .get(&CART_ENTRY)
            .map(|s| s.iter().copied().collect::<Vec<_>>()),
        Some(vec![Miss::NoCode(0x2800)])
    );
}

#[test]
fn the_vector_written_to_the_3853_is_an_interrupt_root() {
    let mut rom = cart(&[
        0x20, 0x0A, 0x27, 0x0C, 0x20, 0x40, 0x27, 0x0D, 0x1B, 0x90, 0xFF,
    ]);
    at(&mut rom, 0x0A40, &[0x1C]);
    let r = analyze(
        &Image::new(None, &rom, Board::Ram3853),
        &[],
        Config::default(),
    );
    assert!(r.complete(), "{:?}", r.unresolved);
    assert!(r.vectors.contains(&0x0A40));
    assert!(r.instructions.contains_key(&0x0A40));
    let plain = analyze(&Image::new(None, &rom, Board::Rom), &[], Config::default());
    assert!(plain.vectors.is_empty());
}

#[test]
fn a_write_to_the_multicart_bank_register_is_reported() {
    let mut rom = vec![0xFFu8; 0x4_0000];
    let code = [0x55, 0x2B, 0x2A, 0x30, 0x00, 0x20, 0x01, 0x17, 0x90, 0xFF];
    rom[..code.len()].copy_from_slice(&code);
    let r = analyze(
        &Image::new(None, &rom, Board::Multi),
        &[],
        Config::default(),
    );
    assert!(
        r.unresolved
            .get(&0x0807)
            .is_some_and(|s| s.contains(&Miss::BankSwitch)),
        "{:?}",
        r.unresolved
    );
}
