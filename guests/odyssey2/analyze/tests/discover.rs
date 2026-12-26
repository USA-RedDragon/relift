//! Discovery on synthetic 8048 programs assembled here.

use relift_odyssey2_analyze::{BIOS_SOURCE, Config, Image, Loc, Miss, Source, analyze};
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
    r.unresolved
        .iter()
        .find(|(l, _)| l.addr == at)
        .map(|(_, s)| s.iter().copied().collect())
}

fn at(r: &relift_odyssey2_analyze::Report, src: Source, addr: u16) -> Option<&Vec<u8>> {
    r.code.get(&Loc { src, addr })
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
    let mut found: Vec<u16> = r.code.keys().map(|l| l.addr).collect();
    found.sort_unstable();
    assert_eq!(found, vec![0x000, 0x003, 0x007, 0x400, 0x401]);
    assert!(at(&r, BIOS_SOURCE, 0x000).is_some());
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
        assert!(r.has(a), "{a:03x}");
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
    assert!(r.has(0x810), "{:?}", r.code);
    assert!(!r.has(0x010));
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
    assert_eq!(at(&r, 0, 0x404), Some(&vec![0x84, 0x04]));
    assert_eq!(r.pages.iter().copied().collect::<Vec<_>>(), vec![0, 1]);
    assert!(r.switches.contains(&Loc {
        src: 1,
        addr: 0x400
    }));
}

#[test]
fn a_page_not_known_is_followed_in_every_page() {
    let mut rom = vec![0xFFu8; 0x2000];
    put(&mut rom, 0x1800, &[0x39, 0x84, 0x04]);
    for p in 0..4 {
        put(&mut rom, p * 0x800 + 4, &[0x84, 0x04]);
    }
    let r = analyze(
        &Image::new(None, &rom, Board::Standard),
        &[0x400],
        Config::default(),
    );
    assert!(r.complete(), "{:?}", r.unresolved);
    for p in 0..4 {
        assert_eq!(at(&r, p, 0x404), Some(&vec![0x84, 0x04]), "page {p}");
    }
    assert!(r.all_pages.contains(&0x401));
    assert_eq!(r.pages.len(), 4);
}

#[test]
fn one_address_with_different_bytes_in_two_pages_is_two_instructions() {
    let mut rom = vec![0xFFu8; 0x1000];
    put(&mut rom, 0x800, &[0x99, 0xFC, 0x84, 0x00]);
    put(&mut rom, 0x000, &[0x89, 0x03, 0x84, 0x00]);
    let r = analyze(
        &Image::new(None, &rom, Board::Standard),
        &[0x400],
        Config::default(),
    );
    assert!(r.complete(), "{:?}", r.unresolved);
    assert_eq!(at(&r, 1, 0x400), Some(&vec![0x99, 0xFC]));
    assert_eq!(at(&r, 0, 0x400), Some(&vec![0x89, 0x03]));
}

#[test]
fn a_jump_while_a11_is_not_known_is_followed_under_both() {
    let mut rom = vec![0xFFu8; 0x800];
    put(&mut rom, 0x000, &[0x96, 0x03, 0xF5, 0x84, 0x20]);
    put(&mut rom, 0x020, &[0x84, 0x20]);
    put(&mut rom, 0x420, &[0x84, 0x20]);
    let r = analyze(
        &Image::new(None, &rom, Board::Standard),
        &[0x400],
        Config {
            states: 1,
            ..Config::default()
        },
    );
    assert!(r.complete(), "{:?}", r.unresolved);
    assert!(r.has(0x420) && r.has(0xC20), "{:?}", r.code);
}

#[test]
fn the_latch_board_follows_every_latch_value_when_the_latch_is_not_known() {
    let mut rom = vec![0xFFu8; 0x4000];
    let last = 7 * 0x800;
    put(
        &mut rom,
        last,
        &[0x99, 0xEF, 0xB8, 0x80, 0xF9, 0x90, 0x99, 0xFE],
    );
    for p in 0..8 {
        put(&mut rom, p * 0x800 + 8, &[0x84, 0x08]);
    }
    let r = analyze(
        &Image::new(None, &rom, Board::Latch16k),
        &[0x400],
        Config::default(),
    );
    assert!(r.complete(), "{:?}", r.unresolved);
    assert_eq!(r.pages.len(), 8, "{:?}", r.pages);
    for p in 0..8u16 {
        assert!(at(&r, p, 0x408).is_some(), "page {p}");
    }
    assert!(r.switches.contains(&Loc {
        src: 7,
        addr: 0x405
    }));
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

fn irq_counter(enable: u8) -> Vec<u8> {
    let mut b = vec![0u8; 0x400];
    let mut put = |off: usize, bytes: &[u8]| b[off..off + bytes.len()].copy_from_slice(bytes);
    put(0x000, &[0x04, 0x20]);
    put(0x003, &[0x04, 0x10]);
    put(0x007, &[0x93]);
    put(0x010, &[0xD5, 0xB8, 0x30, 0x10, 0x93]);
    put(
        0x020,
        &[
            enable, 0xB8, 0x30, 0xB0, 0x00, 0xF0, 0x96, 0x2A, 0x04, 0x25, 0x04, 0x2A,
        ],
    );
    b
}

#[test]
fn ram_an_interrupt_handler_stores_to_is_not_known_after_a_sync_point() {
    let img = Image::new(Some(&irq_counter(0x05)), &[], Board::Standard);
    let r = analyze(&img, &[], Config::default());
    assert!(r.complete(), "{:?}", r.unresolved);
    assert!(at(&r, BIOS_SOURCE, 0x013).is_some());
    assert!(at(&r, BIOS_SOURCE, 0x028).is_some());
    assert!(at(&r, BIOS_SOURCE, 0x02A).is_some());
}

#[test]
fn ram_stays_known_while_interrupts_are_off() {
    let img = Image::new(Some(&irq_counter(0x15)), &[], Board::Standard);
    let r = analyze(&img, &[], Config::default());
    assert!(r.complete(), "{:?}", r.unresolved);
    assert!(at(&r, BIOS_SOURCE, 0x028).is_some());
    assert!(at(&r, BIOS_SOURCE, 0x02A).is_none());
}
