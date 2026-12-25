//! Discovery on synthetic 8048 programs assembled here.

use relift_odyssey2_analyze::{Config, Image, Miss, analyze};
use relift_odyssey2_formats::Board;

fn bios(code: &[u8]) -> Vec<u8> {
    let mut b = vec![0u8; 0x400];
    b[..code.len()].copy_from_slice(code);
    b[0x003] = 0x93;
    b[0x007] = 0x93;
    b
}

fn put(rom: &mut [u8], off: usize, bytes: &[u8]) {
    rom[off..off + bytes.len()].copy_from_slice(bytes);
}

fn misses(r: &relift_odyssey2_analyze::Report, at: u16) -> Option<Vec<Miss>> {
    r.unresolved.get(&at).map(|s| s.iter().copied().collect())
}

#[test]
fn the_bios_reset_reaches_the_cartridge_and_the_vectors_are_roots() {
    let b = bios(&[0x84, 0x00]);
    let mut rom = vec![0xFFu8; 0x800];
    put(&mut rom, 0, &[0x00, 0x84, 0x01]);
    let r = analyze(
        &Image::new(Some(&b), &rom, Board::Standard),
        &[],
        Config::default(),
    );
    assert!(r.complete(), "{:?}", r.unresolved);
    let found: Vec<u16> = r.instructions.keys().copied().collect();
    assert_eq!(found, vec![0x000, 0x003, 0x007, 0x400, 0x401]);
}

#[test]
fn a_call_returns_to_the_caller_and_a_jmpp_table_gives_its_target() {
    let mut rom = vec![0xFFu8; 0x800];
    put(&mut rom, 0, &[0x94, 0x10, 0x23, 0x20, 0xB3]);
    put(&mut rom, 0x10, &[0x83]);
    put(&mut rom, 0x20, &[0x30]);
    put(&mut rom, 0x30, &[0x84, 0x30]);
    let r = analyze(
        &Image::new(None, &rom, Board::Standard),
        &[0x400],
        Config::default(),
    );
    assert!(r.complete(), "{:?}", r.unresolved);
    for a in [0x400, 0x402, 0x404, 0x410, 0x430] {
        assert!(r.instructions.contains_key(&a), "{a:03x}");
    }
    assert!(r.returns.contains(&0x402));
}

#[test]
fn a_jump_through_an_unknown_value_is_reported_not_guessed() {
    let mut rom = vec![0xFFu8; 0x800];
    put(&mut rom, 0, &[0xB3]);
    let r = analyze(
        &Image::new(None, &rom, Board::Standard),
        &[0x400],
        Config::default(),
    );
    assert!(!r.complete());
    assert_eq!(misses(&r, 0x400), Some(vec![Miss::Computed]));
}

#[test]
fn sel_mb1_puts_a11_into_the_jump() {
    let b = bios(&[0xF5, 0x04, 0x10]);
    let mut rom = vec![0xFFu8; 0x800];
    put(&mut rom, 0x410, &[0x04, 0x10]);
    let r = analyze(
        &Image::new(Some(&b), &rom, Board::Standard),
        &[],
        Config::default(),
    );
    assert!(r.complete(), "{:?}", r.unresolved);
    assert!(r.instructions.contains_key(&0x810), "{:?}", r.instructions);
    assert!(!r.instructions.contains_key(&0x010));
}

#[test]
fn a_known_p1_write_switches_the_page_discovery_reads() {
    let mut rom = vec![0xFFu8; 0x1000];
    put(&mut rom, 0x800, &[0x99, 0xFC]);
    put(&mut rom, 0x002, &[0x84, 0x04, 0x84, 0x04]);
    let r = analyze(
        &Image::new(None, &rom, Board::Standard),
        &[0x400],
        Config::default(),
    );
    assert!(r.complete(), "{:?}", r.unresolved);
    assert_eq!(r.bytes.get(&0x404), Some(&vec![0x84, 0x04]));
    assert_eq!(r.pages.iter().copied().collect::<Vec<_>>(), vec![0, 1]);
}

#[test]
fn a_page_not_known_is_reported() {
    let mut rom = vec![0xFFu8; 0x1000];
    put(&mut rom, 0x800, &[0x39, 0x84, 0x04]);
    let r = analyze(
        &Image::new(None, &rom, Board::Standard),
        &[0x400],
        Config::default(),
    );
    assert_eq!(misses(&r, 0x400), Some(vec![Miss::NoCode(0x401)]));
}

#[test]
fn one_address_with_different_bytes_in_two_pages_is_reported() {
    let mut rom = vec![0xFFu8; 0x1000];
    put(&mut rom, 0x800, &[0x99, 0xFC, 0x84, 0x00]);
    put(&mut rom, 0x000, &[0x89, 0x03, 0x84, 0x00]);
    let r = analyze(
        &Image::new(None, &rom, Board::Standard),
        &[0x400],
        Config::default(),
    );
    assert!(
        r.unresolved.values().any(|s| s.contains(&Miss::Overlay)),
        "{:?}",
        r.unresolved
    );
}

#[test]
fn the_latch_board_follows_a_known_latch_write() {
    let mut rom = vec![0xFFu8; 0x4000];
    let last = 7 * 0x800;
    put(
        &mut rom,
        last,
        &[0x99, 0xEF, 0xB8, 0x80, 0x23, 0x02, 0x90, 0x99, 0xFE],
    );
    put(&mut rom, 2 * 0x800 + 9, &[0x84, 0x09]);
    let r = analyze(
        &Image::new(None, &rom, Board::Latch16k),
        &[0x400],
        Config::default(),
    );
    assert!(r.complete(), "{:?}", r.unresolved);
    assert_eq!(r.pages.iter().copied().collect::<Vec<_>>(), vec![2, 7]);
}
