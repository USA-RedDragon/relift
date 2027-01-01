//! Discovery on synthetic F8 programs assembled here.

use relift_channelf_analyze::{
    CART_ENTRY, Config, FIXED_SOURCE, Image, Loc, MULTI_BANKS, Miss, Report, Source,
    analyze as discover,
};
use relift_channelf_formats::Board;

fn cart(code: &[u8]) -> Vec<u8> {
    let mut rom = vec![0x55, 0x2B];
    rom.extend_from_slice(code);
    rom.resize(0x800, 0xFF);
    rom
}

fn misses(r: &Report, addr: u16) -> Option<Vec<Miss>> {
    r.unresolved
        .iter()
        .find(|(l, _)| l.addr == addr)
        .map(|(_, s)| s.iter().copied().collect())
}

fn fixed(addr: u16) -> Loc {
    Loc {
        src: FIXED_SOURCE,
        addr,
    }
}

fn multi_offset(bank: usize, addr: u16) -> usize {
    usize::from(addr - 0x0800) + (bank & 0x1F) * 0x2000 + (bank >> 5) * 0x1000
}

fn multi(code: &[u8]) -> Vec<u8> {
    let mut rom: Vec<u8> = [0x90u8, 0xFF]
        .iter()
        .copied()
        .cycle()
        .take(0x4_0000)
        .collect();
    rom[..code.len()].copy_from_slice(code);
    rom
}

fn at(rom: &mut [u8], addr: u16, bytes: &[u8]) {
    let o = usize::from(addr - 0x800);
    rom[o..o + bytes.len()].copy_from_slice(bytes);
}

#[test]
fn interrupt_store_can_change_a_saved_return() {
    let mut rom = cart(&[
        0x20, 0x0a, 0x27, 0x0c, 0x20, 0x40, 0x27, 0x0d, 0x1b, 0x20, 0x28, 0x04, 0x70, 0x05, 0x09,
        0x1c,
    ]);
    at(&mut rom, 0x0a40, &[0x04, 0x1c]);
    let r = analyze(
        &Image::new(None, &rom, Board::Ram3853),
        &[],
        Config::default(),
    );
    assert!(!r.truncated && r.code.contains_key(&fixed(0x0811)));
    assert!(
        misses(&r, 0x0811).is_some_and(|m| m.contains(&Miss::Computed)),
        "{:?}",
        r.unresolved
    );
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
    let found: Vec<u16> = r.code.keys().map(|l| l.addr).collect();
    assert!(r.code.keys().all(|l| l.src == FIXED_SOURCE));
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
        assert!(r.code.contains_key(&fixed(a)), "{a:04x}");
    }
    assert!(r.returns.contains(&0x0805));
}

#[test]
fn a_jump_through_an_unknown_value_is_reported_not_guessed() {
    let rom = cart(&[0xA4, 0x07, 0x0D]);
    let r = analyze(&Image::new(None, &rom, Board::Rom), &[], Config::default());
    assert!(!r.complete());
    assert_eq!(misses(&r, 0x0804), Some(vec![Miss::Computed]));
}

#[test]
fn a_jump_into_ram_is_reported() {
    let rom = cart(&[0x29, 0x28, 0x00]);
    let r = analyze(
        &Image::new(None, &rom, Board::Ram3853),
        &[],
        Config::default(),
    );
    assert_eq!(misses(&r, CART_ENTRY), Some(vec![Miss::NoCode(0x2800)]));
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
    assert!(r.code.contains_key(&fixed(0x0A40)));
    let plain = analyze(&Image::new(None, &rom, Board::Rom), &[], Config::default());
    assert!(plain.vectors.is_empty());
}

#[test]
fn a_known_write_to_the_multicart_bank_register_goes_on_in_that_bank() {
    let mut rom = multi(&[0x55, 0x2B, 0x2A, 0x30, 0x00, 0x20, 0x01, 0x17, 0x2B]);
    let o = multi_offset(1, 0x0808);
    rom[o..o + 2].copy_from_slice(&[0x90, 0xFF]);
    let r = analyze(
        &Image::new(None, &rom, Board::Multi),
        &[],
        Config::default(),
    );
    assert!(r.complete(), "{:?}", r.unresolved);
    assert!(r.switches.contains(&Loc {
        src: 0,
        addr: 0x0807
    }));
    assert!(r.code.contains_key(&Loc {
        src: 1,
        addr: 0x0808
    }));
    assert!(r.all_banks.is_empty());
    assert_eq!(r.banks.iter().copied().collect::<Vec<_>>(), vec![0, 1]);
}

#[test]
fn a_bank_not_known_is_followed_in_every_bank() {
    let rom = multi(&[
        0x55, 0x2B, 0x2A, 0x28, 0x00, 0x16, 0x2A, 0x30, 0x00, 0x17, 0x2B, 0x2B,
    ]);
    let r = analyze(
        &Image::new(None, &rom, Board::Multi),
        &[],
        Config::default(),
    );
    assert!(r.complete(), "{:?}", r.unresolved);
    assert!(r.all_banks.contains(&0x080A));
    for b in 0..MULTI_BANKS as Source {
        assert!(
            r.code.contains_key(&Loc {
                src: b,
                addr: 0x080A
            }),
            "bank {b}"
        );
    }
    assert_eq!(r.banks.len(), MULTI_BANKS);
}

#[test]
fn one_address_with_different_bytes_in_two_banks_is_two_instructions() {
    let mut rom = multi(&[0x55, 0x2B, 0x2A, 0x30, 0x00, 0x20, 0x01, 0x17, 0x2B]);
    let o = multi_offset(1, 0x0808);
    rom[o..o + 3].copy_from_slice(&[0x29, 0x08, 0x08]);
    rom[multi_offset(0, 0x0808)] = 0x2B;
    rom[multi_offset(0, 0x0809)..multi_offset(0, 0x0809) + 2].copy_from_slice(&[0x90, 0xFF]);
    let r = analyze(
        &Image::new(None, &rom, Board::Multi),
        &[0x0808],
        Config::default(),
    );
    assert!(r.complete(), "{:?}", r.unresolved);
    let b0 = r.code.get(&Loc {
        src: 0,
        addr: 0x0808,
    });
    let b1 = r.code.get(&Loc {
        src: 1,
        addr: 0x0808,
    });
    assert_eq!(b0, Some(&vec![0x2B]));
    assert_eq!(b1, Some(&vec![0x29, 0x08, 0x08]));
}

fn irq_counter(enable: u8) -> Vec<u8> {
    let mut rom = cart(&[
        0x20, 0x0A, 0x27, 0x0C, 0x20, 0x40, 0x27, 0x0D, enable, 0x70, 0x55, 0x7F, 0xF5, 0x94, 0x03,
        0x90, 0xFB, 0x90, 0xFF,
    ]);
    at(&mut rom, 0x0A40, &[0x45, 0x1F, 0x55, 0x1C]);
    rom
}

#[test]
fn scratchpad_an_interrupt_handler_stores_to_is_not_known_after_a_sync_point() {
    let r = analyze(
        &Image::new(None, &irq_counter(0x1B), Board::Ram3853),
        &[],
        Config::default(),
    );
    assert!(r.complete(), "{:?}", r.unresolved);
    assert!(r.code.contains_key(&fixed(0x0A42)));
    assert!(r.code.contains_key(&fixed(0x0811)));
    assert!(r.code.contains_key(&fixed(0x0813)));
}

#[test]
fn scratchpad_stays_known_while_interrupts_are_off() {
    let r = analyze(
        &Image::new(None, &irq_counter(0x1A), Board::Ram3853),
        &[],
        Config::default(),
    );
    assert!(r.complete(), "{:?}", r.unresolved);
    assert!(r.code.contains_key(&fixed(0x0811)));
    assert!(!r.code.contains_key(&fixed(0x0813)));
}
#[test]
fn disjoint_vector_installations_do_not_cross_pair() {
    let mut rom = cart(&[0x20, 0x0a, 0x27, 0x0c, 0x20, 0x40, 0x27, 0x0d, 0x90, 0xff]);
    at(
        &mut rom,
        0x900,
        &[0x20, 0x0b, 0x27, 0x0c, 0x20, 0x50, 0x27, 0x0d, 0x90, 0xff],
    );
    for a in [0xa40, 0xb50, 0xa50, 0xb40] {
        at(&mut rom, a, &[0x1c]);
    }
    let r = analyze(
        &Image::new(None, &rom, Board::Ram3853),
        &[0x900],
        Config::default(),
    );
    assert_eq!(r.vectors, std::collections::BTreeSet::from([0xa40, 0xb50]));
    assert!(!r.has(0xa50) && !r.has(0xb40));
}
#[test]
fn unknown_data_counter_is_not_an_io_port() {
    let rom = cart(&[0x17, 0x90, 0xff]);
    let r = analyze(
        &Image::new(None, &rom, Board::Ram3853),
        &[],
        Config::default(),
    );
    assert!(r.vectors.is_empty() && r.complete());
    let rom = cart(&[0x27, 0x0c, 0x90, 0xff]);
    let r = analyze(
        &Image::new(None, &rom, Board::Ram3853),
        &[],
        Config::default(),
    );
    assert_eq!(misses(&r, CART_ENTRY), Some(vec![Miss::Vector]));
}
#[test]
fn a_return_in_another_bank_is_not_already_seen() {
    let mut rom = multi(&[0x55, 0x2b, 0x94, 0x04, 0x28, 0x09, 0x00, 0x90, 0xff]);
    at(&mut rom, 0x900, &[0x2a, 0x30, 0, 0x20, 1, 0x17]);
    let o = multi_offset(1, 0x906);
    rom[o..o + 2].copy_from_slice(&[0x09, 0x1c]);
    let o = multi_offset(1, 0x807);
    rom[o..o + 2].copy_from_slice(&[0x90, 0xff]);
    let r = analyze(
        &Image::new(None, &rom, Board::Multi),
        &[],
        Config::default(),
    );
    assert!(r.returns.contains(&0x807));
    assert!(r.code.contains_key(&Loc {
        src: 1,
        addr: 0x907
    }));
    let sources: Vec<_> = r
        .code
        .keys()
        .filter(|k| k.addr == 0x807)
        .map(|k| k.src)
        .collect();
    assert_eq!(sources, vec![0, 1]);
}
#[test]
fn bank_write_is_a_dispatch_even_if_the_bank_is_unchanged() {
    let rom = multi(&[0x55, 0x2b, 0x2a, 0x30, 0, 0x20, 0, 0x17, 0x90, 0xff]);
    let r = analyze(
        &Image::new(None, &rom, Board::Multi),
        &[],
        Config::default(),
    );
    assert_eq!(
        r.switches,
        std::collections::BTreeSet::from([Loc {
            src: 0,
            addr: 0x807
        }])
    );
    assert!(r.complete());
}
#[test]
fn an_assumed_bank_miss_is_not_a_proven_miss() {
    let mut rom = multi(&[0x55, 0x2b, 0x2a, 0x30, 0, 0x17]);
    let o = multi_offset(2, 0x806);
    rom[o..o + 3].copy_from_slice(&[0x29, 0x28, 0]);
    let r = analyze(
        &Image::new(None, &rom, Board::Multi),
        &[],
        Config::default(),
    );
    assert!(r.complete());
    assert_eq!(
        r.guessed.get(&Loc {
            src: 2,
            addr: 0x806
        }),
        Some(&std::collections::BTreeSet::from([Miss::NoCode(0x2800)]))
    );
}
#[test]
fn an_unresolved_callee_keeps_its_continuation() {
    let mut rom = cart(&[0x28, 0x09, 0x00, 0x90, 0xff]);
    at(&mut rom, 0x900, &[0x0d]);
    let r = analyze(&Image::new(None, &rom, Board::Rom), &[], Config::default());
    assert!(r.has(0x805));
    assert_eq!(misses(&r, 0x900), Some(vec![Miss::Computed]));
}

#[test]
fn a_known_zero_flag_is_independent_of_interrupt_enable() {
    let rom = cart(&[0x20, 0x55, 0x25, 0x55, 0x94, 0x03, 0x90, 0xff, 0x90, 0xff]);
    let r = analyze(&Image::new(None, &rom, Board::Rom), &[], Config::default());
    assert!(r.has(0x808));
    assert!(!r.has(0x80a));
}
#[test]
fn an_unknown_zero_flag_keeps_both_paths() {
    let rom = cart(&[0x25, 0x55, 0x94, 0x03, 0x90, 0xff, 0x90, 0xff]);
    let r = analyze(&Image::new(None, &rom, Board::Rom), &[], Config::default());
    assert!(r.has(0x806));
    assert!(r.has(0x808));
}
#[test]
fn two_known_values_at_a_shared_jump_reach_both_targets() {
    let mut rom = cart(&[
        0x20, 0x0a, 0x06, 0x94, 0x07, 0x20, 0x10, 0x07, 0x29, 0x09, 0x00, 0x20, 0x20, 0x07, 0x29,
        0x09, 0x00,
    ]);
    at(&mut rom, 0x900, &[0x0d]);
    for pc in [0xa10, 0xa20] {
        at(&mut rom, pc, &[0x90, 0xff]);
    }
    let r = analyze(&Image::new(None, &rom, Board::Rom), &[], Config::default());
    assert!(r.has(0xa10) && r.has(0xa20), "{:?}", r.unresolved);
    assert!(r.complete());
}
fn installed_call(known: bool, inside: bool) -> Report {
    let mut rom = cart(&[
        0x20, 0x0a, 0x27, 0x0c, 0x20, 0x40, 0x27, 0x0d, 0x1b, 0x70, 0x55, 0x45, 0x07, 0x20, 0x0b,
        0x06, 0x0d,
    ]);
    let mut irq = vec![0x28, 0x0a, 0x80];
    if !inside {
        irq.extend([0x71, 0x55]);
    }
    irq.extend([0x90, 0xff]);
    at(&mut rom, 0xa40, &irq);
    let mut sub = if inside { vec![0x71, 0x55] } else { vec![] };
    if !known {
        sub.push(0x09);
    }
    sub.push(0x1c);
    at(&mut rom, 0xa80, &sub);
    at(&mut rom, 0xb00, &[0x90, 0xff]);
    analyze(
        &Image::new(None, &rom, Board::Ram3853),
        &[],
        Config::default(),
    )
}
#[test]
fn installed_call_writes_in_the_callee_invalidate_a_target() {
    for known in [true, false] {
        let r = installed_call(known, true);
        assert_eq!(
            misses(&r, 0x812),
            Some(vec![Miss::Computed]),
            "known={known} {:?}",
            r.unresolved
        );
    }
}
#[test]
fn installed_call_writes_after_the_return_invalidate_a_target() {
    for known in [true, false] {
        let r = installed_call(known, false);
        assert_eq!(
            misses(&r, 0x812),
            Some(vec![Miss::Computed]),
            "known={known} {:?}",
            r.unresolved
        );
    }
}

fn analyze(img: &Image, extra: &[u16], config: Config) -> Report {
    relift_discover::engine::agenda::check_order(
        || discover(img, extra, config),
        |a, b| {
            assert_eq!(a.code, b.code);
            assert_eq!(a.unresolved, b.unresolved);
        },
    )
}
