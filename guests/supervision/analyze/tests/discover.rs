//! Discovery on synthetic 65SC02 cartridges assembled here.

mod order;
use order::analyze;
use relift_supervision_analyze::{Config, FIXED_SOURCE, Image, Loc, Miss, RAM_SOURCE, Report};

const BANK: usize = 0x4000;

fn cart(banks: usize) -> Vec<u8> {
    let mut rom = vec![0xFFu8; banks * BANK];
    let fixed = (banks - 1) * BANK;
    put(&mut rom, fixed + 0x3F00, &[0x40]);
    put(
        &mut rom,
        fixed + 0x3FFA,
        &[0x00, 0xFF, 0x00, 0xE0, 0x00, 0xFF],
    );
    rom
}

fn put(rom: &mut [u8], off: usize, bytes: &[u8]) {
    rom[off..off + bytes.len()].copy_from_slice(bytes);
}

fn fixed(rom: &mut [u8], addr: u16, bytes: &[u8]) {
    let off = rom.len() - BANK + usize::from(addr - 0xC000);
    put(rom, off, bytes);
}

fn banked(rom: &mut [u8], bank: usize, addr: u16, bytes: &[u8]) {
    put(rom, bank * BANK + usize::from(addr - 0x8000), bytes);
}

fn has(r: &Report, src: u32, addr: u16) -> bool {
    r.code.contains_key(&Loc { src, addr })
}

#[test]
fn a_rom_hint_selects_only_its_own_window_start() {
    let mut rom = cart(4);
    fixed(&mut rom, 0xe000, &[0x6c, 0x20, 0]);
    fixed(&mut rom, 0xc200, &[0x4c, 0x23, 0x81]);
    for bank in 0..4 {
        banked(&mut rom, bank, 0x8123, &[0x80, 0xfe]);
    }
    let img = Image::new(&rom);
    let base = analyze(&img, &[], Config::default());
    assert!(!base.unresolved.is_empty());
    let walk = |src, addr| {
        let mut r = base.clone();
        relift_supervision_analyze::add_roots(
            &img,
            &mut r,
            &[Loc { src, addr }],
            Config::default(),
        );
        r
    };
    let selected = walk(2, 0x8123);
    let fixed = walk(FIXED_SOURCE, 0xc200);
    for src in 0..4 {
        assert!(!has(&base, src, 0x8123));
        assert_eq!(has(&selected, src, 0x8123), src == 2);
        assert!(has(&fixed, src, 0x8123));
    }
    assert_eq!(base.unresolved, selected.unresolved);
    assert!(fixed.all_banks.contains(&0x8123));
}

#[test]
fn a_call_into_a_bank_selected_by_a_constant_finds_that_bank_only() {
    let mut rom = cart(4);
    fixed(
        &mut rom,
        0xE000,
        &[
            0xA2, 0xFF, 0x9A, 0xA9, 0x40, 0x8D, 0x26, 0x20, 0x20, 0x00, 0x80, 0x4C, 0x0B, 0xE0,
        ],
    );
    banked(&mut rom, 2, 0x8000, &[0xE8, 0x60]);
    let r = analyze(&Image::new(&rom), &[], Config::default());
    assert!(r.complete(), "{:?}", r.unresolved);
    assert!(
        has(&r, FIXED_SOURCE, 0xE000)
            && has(&r, FIXED_SOURCE, 0xE00B)
            && has(&r, FIXED_SOURCE, 0xFF00)
    );
    assert!(has(&r, 2, 0x8000) && has(&r, 2, 0x8001));
    for b in [0, 1, 3] {
        assert!(!has(&r, b, 0x8000), "bank {b}");
    }
    assert!(r.all_banks.is_empty());
}

#[test]
fn a_window_target_under_an_unknown_bank_is_found_in_every_bank() {
    let mut rom = cart(4);
    fixed(
        &mut rom,
        0xE000,
        &[
            0xA2, 0xFF, 0x9A, 0xA5, 0x10, 0x8D, 0x26, 0x20, 0x20, 0x00, 0x80, 0x4C, 0x0B, 0xE0,
        ],
    );
    for b in 0..4 {
        banked(&mut rom, b, 0x8000, &[0x60]);
    }
    let r = analyze(&Image::new(&rom), &[], Config::default());
    assert!(r.complete(), "{:?}", r.unresolved);
    assert!(r.all_banks.contains(&0x8000));
    for b in 0..4 {
        assert!(has(&r, b, 0x8000), "bank {b}");
    }
}

#[test]
fn a_jump_table_in_rom_and_an_indexed_one_give_their_targets() {
    let mut rom = cart(1);
    fixed(&mut rom, 0xE000, &[0xA2, 0x02, 0x7C, 0x00, 0xE1]);
    fixed(&mut rom, 0xE100, &[0x00, 0xE2, 0x10, 0xE2]);
    fixed(&mut rom, 0xE210, &[0x6C, 0x00, 0xE3]);
    fixed(&mut rom, 0xE300, &[0x20, 0xE2]);
    fixed(&mut rom, 0xE220, &[0x4C, 0x20, 0xE2]);
    let r = analyze(&Image::new(&rom), &[], Config::default());
    assert!(r.complete(), "{:?}", r.unresolved);
    assert!(has(&r, FIXED_SOURCE, 0xE210) && has(&r, FIXED_SOURCE, 0xE220));
    assert!(!has(&r, FIXED_SOURCE, 0xE200));
}

#[test]
fn a_possible_selector_store_keeps_the_window_continuation() {
    let mut rom = cart(2);
    fixed(&mut rom, 0xe000, &[0x4c, 0, 0x80]);
    banked(&mut rom, 0, 0x8000, &[0x91, 0x10]);
    for b in 0..2 {
        banked(&mut rom, b, 0x8002, &[0x4c, 2, 0x80]);
    }
    let r = analyze(&Image::new(&rom), &[], Config::default());
    assert!(r.switches.contains(&Loc {
        src: 0,
        addr: 0x8000
    }));
    for b in 0..2 {
        assert!(has(&r, b, 0x8002), "bank {b}: {:?}", r.unresolved);
    }
    assert!(r.complete());
}

#[test]
fn a_known_inner_return_preserves_the_outer_call_scope() {
    let mut rom = cart(2);
    fixed(&mut rom, 0xe000, &[0x4c, 0, 0x80]);
    banked(&mut rom, 0, 0x8000, &[0x20, 0, 0xe1, 0x4c, 3, 0x80]);
    banked(&mut rom, 1, 0x8003, &[0x4c, 3, 0x80]);
    fixed(
        &mut rom,
        0xe100,
        &[
            0x78, 0xa2, 0xf0, 0x9a, 0x20, 0x10, 0xe1, 0xa9, 0x20, 0x8d, 0x26, 0x20, 0x60,
        ],
    );
    fixed(&mut rom, 0xe110, &[0x60]);
    let r = analyze(&Image::new(&rom), &[], Config::default());
    assert!(has(&r, 1, 0x8003));
}

#[test]
fn unrelated_returns_do_not_exchange_window_banks() {
    let mut rom = cart(2);
    fixed(
        &mut rom,
        0xe000,
        &[
            0xa5, 0x10, 0xf0, 3, 0x4c, 0, 0x80, 0xa9, 0x20, 0x8d, 0x26, 0x20, 0x4c, 0x20, 0x80,
        ],
    );
    banked(&mut rom, 0, 0x8000, &[0x20, 0x00, 0xe1, 0x4c, 3, 0x80]);
    banked(&mut rom, 1, 0x8020, &[0x20, 0x10, 0xe1, 0x4c, 0x23, 0x80]);
    fixed(&mut rom, 0xe100, &[0x60]);
    fixed(&mut rom, 0xe110, &[0x60]);
    banked(&mut rom, 1, 0x8003, &[0x4c, 3, 0x80]);
    banked(&mut rom, 0, 0x8023, &[0x4c, 0x23, 0x80]);
    let r = analyze(&Image::new(&rom), &[], Config::default());
    assert!(has(&r, 0, 0x8003) && has(&r, 1, 0x8023));
    assert!(!has(&r, 1, 0x8003) && !has(&r, 0, 0x8023));
}

fn flagged_table() -> Vec<u8> {
    let mut rom = cart(1);
    fixed(
        &mut rom,
        0xe000,
        &[
            0xa6, 0x40, 0xbd, 0x19, 0xe0, 0xd0, 1, 0x60, 0xa5, 0x40, 0x0a, 0xaa, 0xbd, 0x1d, 0xe0,
            0x85, 0x30, 0xbd, 0x1e, 0xe0, 0x85, 0x31, 0x6c, 0x30, 0,
        ],
    );
    fixed(&mut rom, 0xe019, &[0, 1, 0, 2]);
    fixed(
        &mut rom,
        0xe01d,
        &[0, 0xe1, 0x25, 0xe0, 0x10, 0xe1, 0x20, 0xe1],
    );
    for addr in [0xe025, 0xe100, 0xe110, 0xe120] {
        fixed(&mut rom, addr, &[0x60, 0]);
    }
    rom
}

#[test]
fn flags_select_words_before_an_out_of_order_handler() {
    let rom = flagged_table();
    let r = analyze(&Image::new(&rom), &[], Config::default());
    assert!(!r.ambient_returns);
    assert!(has(&r, FIXED_SOURCE, 0xe120));
    assert!(has(&r, FIXED_SOURCE, 0xe025));
    assert!(!has(&r, FIXED_SOURCE, 0xe100));
    assert!(!has(&r, FIXED_SOURCE, 0xe110));
    assert!((0xe019..0xe025).all(|p| !has(&r, FIXED_SOURCE, p)));
}

#[test]
fn flags_require_the_same_selector_and_an_enabled_code_boundary() {
    for (addr, byte) in [
        (0xe009, 0x41),
        (0xe005, 0xf0),
        (0xe007, 0xea),
        (0xe003, 0x18),
        (0xe004, 0x01),
        (0xe01a, 0),
        (0xe01f, 0x27),
        (0xe024, 0x20),
    ] {
        let mut rom = flagged_table();
        fixed(&mut rom, addr, &[byte]);
        let r = analyze(&Image::new(&rom), &[], Config::default());
        for target in [0xe025, 0xe100, 0xe110, 0xe120] {
            assert!(!has(&r, FIXED_SOURCE, target), "{addr:x} -> {target:x}");
        }
    }
}

#[test]
fn a_second_entry_or_an_interior_target_invalidates_the_flag_table() {
    for entry in [0xe002, 0xe005, 0xe008, 0xe00c, 0xe016] {
        let rom = flagged_table();
        let r = analyze(&Image::new(&rom), &[entry], Config::default());
        assert!(!has(&r, FIXED_SOURCE, 0xe120), "{entry:x}");
    }
    for target in [0xe019u16, 0xe01c, 0xe01e, 0xe024] {
        let mut rom = flagged_table();
        fixed(&mut rom, 0xe023, &target.to_le_bytes());
        let r = analyze(&Image::new(&rom), &[], Config::default());
        assert!(!has(&r, FIXED_SOURCE, 0xe025), "{target:x}");
    }
}

#[test]
fn a_late_jump_past_the_flag_check_retracts_provisional_roots() {
    let mut rom = flagged_table();
    fixed(&mut rom, 0xe025, &[0x4c, 8, 0xe0]);
    let r = analyze(&Image::new(&rom), &[], Config::default());
    assert!(!has(&r, FIXED_SOURCE, 0xe025));
    assert!(!has(&r, FIXED_SOURCE, 0xe120));
}

#[test]
fn a_disabled_first_word_cannot_override_the_flag_check() {
    let mut rom = flagged_table();
    fixed(&mut rom, 0xe01d, &[0x25, 0xe0]);
    let r = analyze(&Image::new(&rom), &[], Config::default());
    assert!(!has(&r, FIXED_SOURCE, 0xe110));
    assert!(has(&r, FIXED_SOURCE, 0xe120));
    fixed(&mut rom, 0xe023, &[0x1b, 0xe0]);
    let r = analyze(&Image::new(&rom), &[], Config::default());
    assert!(!has(&r, FIXED_SOURCE, 0xe025));
}

#[test]
fn a_pulled_index_needs_the_boundary_of_a_parallel_table() {
    for (parallel, clobber) in [(false, false), (true, false), (true, true)] {
        let mut rom = cart(2);
        let opcode = if parallel { 0xb9 } else { 0xad };
        fixed(
            &mut rom,
            0xe000,
            &[
                0xad, 0x20, 0x20, 0x0a, 0x48, 0xa8, opcode, 4, 0xd0, 0xbe, 5, 0xd0, 0x20, 0, 0xe1,
                0x7a, 0xb9, 0, 0xd0, 0x85, 0x42, 0xb9, 1, 0xd0, 0x85, 0x43, 0x20, 0, 0xe2, 0x4c, 0,
                0xe0,
            ],
        );
        if clobber {
            fixed(&mut rom, 0xe00c, &[0xda, 0xea, 0xea]);
        }
        fixed(&mut rom, 0xe100, &[0x60]);
        fixed(&mut rom, 0xe200, &[0x6c, 0x42, 0]);
        fixed(
            &mut rom,
            0xd000,
            &[0x10, 0xc5, 0x30, 0xe5, 0x40, 0xc6, 0, 0],
        );
        for addr in [0xc510, 0xe530, 0xc640] {
            fixed(&mut rom, addr, &[0x60]);
        }
        let r = analyze(&Image::new(&rom), &[], Config::default());
        assert_eq!(has(&r, FIXED_SOURCE, 0xe530), parallel && !clobber);
        assert!(!has(&r, FIXED_SOURCE, 0xc640));
    }
}

#[test]
fn a_reloaded_selector_stops_at_the_next_referenced_routine() {
    let mut rom = cart(2);
    fixed(&mut rom, 0xe000, &[0x20, 4, 0xd1, 0x4c, 3, 0xe0]);
    fixed(
        &mut rom,
        0xd104,
        &[0xa2, 0xd1, 0xa0, 0, 0xad, 0x20, 2, 0x20, 0, 0xe1, 0x60],
    );
    fixed(&mut rom, 0xe100, &[0x20, 0, 0xe2, 0x6c, 0x64, 0]);
    fixed(
        &mut rom,
        0xe200,
        &[
            0x0a, 0x85, 0x64, 0x90, 1, 0xe8, 0x98, 0x18, 0x65, 0x64, 0x85, 0x64, 0x8a, 0x69, 0,
            0x85, 0x65, 0xa0, 1, 0xb1, 0x64, 0xaa, 0xb2, 0x64, 0xa8, 0x85, 0x64, 0x86, 0x65, 0x60,
        ],
    );
    fixed(&mut rom, 0xd100, &[0x80, 0xc4, 0x50, 0xe6]);
    for addr in [0xc480, 0xe650] {
        fixed(&mut rom, addr, &[0x60]);
    }
    let r = analyze(&Image::new(&rom), &[], Config::default());
    assert!(has(&r, FIXED_SOURCE, 0xe650));
    assert!(!has(&r, FIXED_SOURCE, 0xd1a2));
}

#[test]
fn a_caller_selects_one_word_for_a_copied_callback() {
    for selector in [0, 1] {
        let mut rom = cart(2);
        fixed(
            &mut rom,
            0xe000,
            &[
                0xad, 0x20, 0x20, 0xf0, 5, 0xa9, selector, 0x20, 0x40, 0xe0, 0xad, 0x20, 0x20,
                0x4c, 0x40, 0xe0,
            ],
        );
        fixed(
            &mut rom,
            0xe040,
            &[
                0x8e, 0x14, 2, 0x8c, 0x15, 2, 0x48, 0xa2, 0xd1, 0xa0, 0x40, 0x20, 0, 0xe2, 0x8e,
                0x11, 2, 0x8c, 0x10, 2, 0x68, 0x6c, 0x10, 2,
            ],
        );
        fixed(
            &mut rom,
            0xe200,
            &[
                0x0a, 0x85, 0x64, 0x90, 1, 0xe8, 0x98, 0x18, 0x65, 0x64, 0x85, 0x64, 0x8a, 0x69, 0,
                0x85, 0x65, 0xa0, 1, 0xb1, 0x64, 0xaa, 0xb2, 0x64, 0xa8, 0x85, 0x64, 0x86, 0x65,
                0x60,
            ],
        );
        fixed(
            &mut rom,
            0xd140,
            &[0x80, 0xe4, 0x50, 0xe6, 0x80, 0xe7, 0, 0],
        );
        for addr in [0xe480, 0xe650, 0xe780] {
            let [lo, hi] = u16::to_le_bytes(addr);
            fixed(&mut rom, addr, &[0x4c, lo, hi]);
        }
        let r = analyze(&Image::new(&rom), &[], Config::default());
        assert_eq!(has(&r, FIXED_SOURCE, 0xe480), selector == 0);
        assert_eq!(has(&r, FIXED_SOURCE, 0xe650), selector == 1);
        assert!(
            r.unresolved
                .get(&Loc {
                    src: FIXED_SOURCE,
                    addr: 0xe055
                })
                .is_some_and(|misses| misses.contains(&Miss::Computed))
        );
        assert!(!has(&r, FIXED_SOURCE, 0xe780));
    }
}

#[test]
fn a_word_fetch_helper_dispatches_through_ram_or_a_copied_callback() {
    for copied in [false, true] {
        let mut rom = cart(2);
        let mut program = vec![0xad, 0x20, 0x20, 0x29, 1, 0xa2, 0xd1, 0xa0, 0x40];
        if copied {
            program.extend([0x20, 0, 0xe2, 0x8e, 0x11, 2, 0x8c, 0x10, 2, 0x6c, 0x10, 2]);
        } else {
            program.extend([0x20, 0, 0xe1, 0x4c, 0x0c, 0xe0]);
        }
        fixed(&mut rom, 0xe000, &program);
        fixed(&mut rom, 0xe100, &[0x20, 0, 0xe2, 0x6c, 0x64, 0]);
        fixed(
            &mut rom,
            0xe200,
            &[
                0x0a, 0x85, 0x64, 0x90, 1, 0xe8, 0x98, 0x18, 0x65, 0x64, 0x85, 0x64, 0x8a, 0x69, 0,
                0x85, 0x65, 0xa0, 1, 0xb1, 0x64, 0xaa, 0xb2, 0x64, 0xa8, 0x85, 0x64, 0x86, 0x65,
                0x60,
            ],
        );
        fixed(&mut rom, 0xd140, &[0x80, 0xe4, 0x50, 0xe6, 0x80, 0xe7]);
        for addr in [0xe480, 0xe650, 0xe780] {
            let [lo, hi] = u16::to_le_bytes(addr);
            fixed(&mut rom, addr, &[0x4c, lo, hi]);
        }
        let r = analyze(&Image::new(&rom), &[], Config::default());
        assert!(
            has(&r, FIXED_SOURCE, 0xe480) && has(&r, FIXED_SOURCE, 0xe650),
            "{copied} {:?}",
            r.unresolved
        );
        assert!(!has(&r, FIXED_SOURCE, 0xe780));
    }
}

#[test]
fn an_operand_that_looks_like_a_jump_does_not_split_a_dispatch_table() {
    let mut rom = cart(2);
    fixed(
        &mut rom,
        0xe000,
        &[
            0xad, 0x20, 0x20, 0xd0, 2, 0xb1, 0x4c, 0x02, 0xd0, 0x20, 6, 0xd0, 0xad, 0x20, 0x20,
            0x0a, 0xaa, 0xbd, 0, 0xd0, 0x85, 0x42, 0xbd, 1, 0xd0, 0x85, 0x43, 0x6c, 0x42, 0,
        ],
    );
    fixed(
        &mut rom,
        0xd000,
        &[0x10, 0xe4, 0x20, 0xe5, 0x30, 0xe6, 0x60],
    );
    for addr in [0xe410, 0xe520, 0xe630] {
        let [lo, hi] = u16::to_le_bytes(addr);
        fixed(&mut rom, addr, &[0x4c, lo, hi]);
    }
    let r = analyze(&Image::new(&rom), &[0xe006], Config::default());
    assert!(has(&r, FIXED_SOURCE, 0xe005) && has(&r, FIXED_SOURCE, 0xe006));
    assert!(has(&r, FIXED_SOURCE, 0xe630));
}

#[test]
fn masked_table_survives_disjoint_work_until_the_call_stub() {
    for scratch in [0x24, 0x42] {
        let mut rom = cart(2);
        fixed(
            &mut rom,
            0xe000,
            &[
                0xad, 0x20, 0x20, 0x29, 1, 0x0a, 0xa8, 0xb9, 0, 0xd0, 0x85, 0x42, 0xb9, 1, 0xd0,
                0x85, 0x43, 0xbd, 0, 4, 0x64, scratch, 0x06, scratch, 0x26, scratch, 0xda, 0x20, 0,
                0xe1, 0x4c, 0x1d, 0xe0,
            ],
        );
        fixed(&mut rom, 0xe100, &[0x6c, 0x42, 0]);
        fixed(&mut rom, 0xd000, &[0x60, 0xe4, 0x70, 0xe5, 0x60, 0xe6]);
        for addr in [0xe460, 0xe570, 0xe660] {
            let [l, h] = u16::to_le_bytes(addr);
            fixed(&mut rom, addr, &[0x4c, l, h]);
        }
        let r = analyze(&Image::new(&rom), &[], Config::default());
        assert_eq!(has(&r, FIXED_SOURCE, 0xe460), scratch == 0x24);
        assert_eq!(has(&r, FIXED_SOURCE, 0xe570), scratch == 0x24);
        assert!(!has(&r, FIXED_SOURCE, 0xe660));
    }
}

#[test]
fn a_compare_bounds_a_ram_jump_table_before_padding() {
    let mut rom = cart(2);
    fixed(
        &mut rom,
        0xe000,
        &[
            0xad, 0x20, 0x20, 0xc9, 3, 0xb0, 0xf9, 0x64, 0x21, 0x0a, 0xaa, 0xa9, 0x4c, 0x85, 0x50,
            0xbd, 0, 0xd0, 0x85, 0x51, 0xbd, 1, 0xd0, 0x85, 0x52, 0x20, 0x50, 0, 0x4c, 0, 0xe0,
        ],
    );
    fixed(
        &mut rom,
        0xd000,
        &[0x0a, 0xd0, 0x70, 0xe5, 0x60, 0xe6, 0x20, 0xe7, 0, 0],
    );
    for addr in [0xd00a, 0xe570, 0xe660, 0xe720] {
        fixed(&mut rom, addr, &[0x60]);
    }
    let r = analyze(&Image::new(&rom), &[], Config::default());
    assert!(has(&r, RAM_SOURCE, 0x50));
    assert!(has(&r, FIXED_SOURCE, 0xe660));
    assert!(!has(&r, FIXED_SOURCE, 0xe720));
}

#[test]
fn a_called_routine_marks_the_end_of_a_ram_jump_table() {
    let mut rom = cart(2);
    fixed(
        &mut rom,
        0xe000,
        &[
            0x20, 4, 0xd0, 0xad, 0x20, 0x20, 0x0a, 0xaa, 0xa9, 0x4c, 0x85, 0x50, 0xbd, 0, 0xd0,
            0x85, 0x51, 0xbd, 1, 0xd0, 0x85, 0x52, 0x20, 0x50, 0, 0x4c, 0x19, 0xe0,
        ],
    );
    fixed(&mut rom, 0xd000, &[0x60, 0xe4, 0x70, 0xe5, 0x60, 0xe6]);
    for addr in [0xe460, 0xe570, 0xe660] {
        fixed(&mut rom, addr, &[0x60]);
    }
    let r = analyze(&Image::new(&rom), &[], Config::default());
    assert!(has(&r, RAM_SOURCE, 0x50));
    assert!(has(&r, FIXED_SOURCE, 0xe460) && has(&r, FIXED_SOURCE, 0xe570));
    assert!(!has(&r, FIXED_SOURCE, 0xe660));
    assert!(!r.complete());
}

#[test]
fn word_pairs_stop_at_the_first_handler_and_keep_the_live_bank() {
    for increment in [false, true] {
        let mut rom = cart(2);
        fixed(
            &mut rom,
            0xe000,
            &[0xa9, 0x20, 0x8d, 0x26, 0x20, 0x4c, 0, 0x80],
        );
        let mut program = vec![0xad, 0x20, 0x20, 0x0a, 0xaa, 0xbd, 0, 0x81, 0x85, 0x42];
        if increment {
            program.push(0xe8);
        }
        program.extend([
            0xbd,
            u8::from(!increment),
            0x81,
            0x85,
            0x43,
            0x9c,
            0x20,
            0x0e,
            0x6c,
            0x42,
            0,
        ]);
        banked(&mut rom, 1, 0x8000, &program);
        banked(&mut rom, 1, 0x8100, &[4, 0x81, 0x40, 0x83, 0x60, 0x84]);
        for addr in [0x8340, 0x8460, 0x8140, 0x8304] {
            let [lo, hi] = u16::to_le_bytes(addr);
            banked(&mut rom, 1, addr, &[0x4c, lo, hi]);
        }
        let r = analyze(&Image::new(&rom), &[], Config::default());
        assert!(has(&r, 1, 0x8104) && has(&r, 1, 0x8340));
        assert!(!has(&r, 1, 0x8460) && !has(&r, 1, 0x8140) && !has(&r, 1, 0x8304));
        assert!(!has(&r, 0, 0x8104));
        assert!(!r.complete());
    }
}

#[test]
fn a_callback_requires_one_intact_definition_at_the_jump() {
    for middle in [
        vec![0xe6, 0x16],
        vec![0xa9, 0x90, 0x85, 0x16],
        vec![0x91, 0x26],
        vec![0x20, 0, 0xe1],
        vec![0x20, 0, 0xe2],
    ] {
        let mut rom = cart(2);
        let mut program = vec![0xa9, 0x80, 0x85, 0x16, 0xa9, 0xe8, 0x85, 0x17];
        program.extend(&middle);
        program.extend([0x6c, 0x16, 0]);
        fixed(&mut rom, 0xe000, &program);
        fixed(&mut rom, 0xe100, &[0x64, 0x16, 0x6c, 0x16, 0]);
        fixed(&mut rom, 0xe200, &[0x91, 0x26, 0x6c, 0x16, 0]);
        for addr in [0xe880, 0xe881, 0xe890, 0xe800] {
            let [l, h] = u16::to_le_bytes(addr);
            fixed(&mut rom, addr, &[0x4c, l, h]);
        }
        let r = analyze(&Image::new(&rom), &[], Config::default());
        assert!(!has(&r, FIXED_SOURCE, 0xe880), "{middle:?}");
    }
}

#[test]
fn a_data_pointer_does_not_install_a_callback_in_a_reused_slot() {
    let mut rom = cart(2);
    fixed(
        &mut rom,
        0xe000,
        &[
            0xa9, 0x80, 0x85, 0x16, 0xa9, 0xe8, 0x85, 0x17, 0x20, 0, 0xe1, 0xad, 0x20, 0x20, 0x85,
            0x16, 0xad, 0x21, 0x20, 0x85, 0x17, 0x6c, 0x16, 0,
        ],
    );
    fixed(&mut rom, 0xe100, &[0xb2, 0x16, 0x60]);
    fixed(&mut rom, 0xe880, &[0x4c, 0x80, 0xe8]);
    let r = analyze(&Image::new(&rom), &[], Config::default());
    assert!(!has(&r, FIXED_SOURCE, 0xe880));
}

#[test]
fn an_installed_callback_survives_a_join_without_crossing_its_bytes() {
    let mut rom = cart(2);
    fixed(
        &mut rom,
        0xe000,
        &[
            0xad, 0x20, 0x20, 0xf0, 10, 0xa9, 0x42, 0x85, 0x22, 0xa9, 0xe2, 0x85, 0x23, 0x80, 8,
            0xa9, 0x76, 0x85, 0x22, 0xa9, 0xe3, 0x85, 0x23, 0x6c, 0x22, 0,
        ],
    );
    for addr in [0xe242, 0xe376, 0xe276, 0xe342] {
        let [lo, hi] = u16::to_le_bytes(addr);
        fixed(&mut rom, addr, &[0x4c, lo, hi]);
    }
    let r = analyze(&Image::new(&rom), &[], Config::default());
    assert!(has(&r, FIXED_SOURCE, 0xe242) && has(&r, FIXED_SOURCE, 0xe376));
    assert!(!has(&r, FIXED_SOURCE, 0xe276) && !has(&r, FIXED_SOURCE, 0xe342));
}

#[test]
fn a_jump_into_work_ram_is_reported_not_run() {
    let mut rom = cart(1);
    fixed(&mut rom, 0xE000, &[0x4C, 0x00, 0x02]);
    let r = analyze(&Image::new(&rom), &[], Config::default());
    let at = Loc {
        src: FIXED_SOURCE,
        addr: 0xE000,
    };
    assert_eq!(
        r.unresolved
            .get(&at)
            .map(|s| s.iter().copied().collect::<Vec<_>>()),
        Some(vec![Miss::NoCode(0x0200)])
    );
}

#[test]
fn a_jump_through_an_unknown_pointer_is_reported() {
    let mut rom = cart(1);
    fixed(&mut rom, 0xE000, &[0x6C, 0x80, 0x00]);
    let r = analyze(&Image::new(&rom), &[], Config::default());
    let at = Loc {
        src: FIXED_SOURCE,
        addr: 0xE000,
    };
    assert!(r.unresolved[&at].contains(&Miss::Computed));
    assert!(!r.complete());
}

#[test]
fn an_unknown_return_goes_back_after_each_call() {
    let mut rom = cart(1);
    fixed(
        &mut rom,
        0xE000,
        &[0x20, 0x00, 0xE1, 0xE8, 0x4C, 0x03, 0xE0],
    );
    fixed(&mut rom, 0xE100, &[0x60]);
    let r = analyze(&Image::new(&rom), &[], Config::default());
    assert!(r.complete(), "{:?}", r.unresolved);
    assert!(has(&r, FIXED_SOURCE, 0xE003) && has(&r, FIXED_SOURCE, 0xE004));
    assert!(r.returns.contains(&Loc {
        src: FIXED_SOURCE,
        addr: 0xE003
    }));
    let _ = RAM_SOURCE;
}

#[test]
fn interrupt_entry_preserves_a_pushed_return() {
    let mut rom = cart(1);
    fixed(
        &mut rom,
        0xe000,
        &[0xa2, 0xff, 0x9a, 0x58, 0x8a, 0x48, 0x48, 0x60],
    );
    let r = analyze(&Image::new(&rom), &[], Config::default());
    let site = Loc {
        src: FIXED_SOURCE,
        addr: 0xe007,
    };
    assert!(!r.truncated && r.code.contains_key(&site));
    assert_eq!(r.unresolved.get(&site), Some(&[Miss::NoCode(0)].into()));
}

#[test]
fn a_nonlocal_return_to_a_known_continuation_is_not_a_dispatch() {
    let mut rom = cart(1);
    fixed(
        &mut rom,
        0xe000,
        &[0xa2, 0xff, 0x9a, 0x58, 0x20, 0x10, 0xe0, 0x4c, 7, 0xe0],
    );
    fixed(&mut rom, 0xe010, &[0x20, 0x20, 0xe0, 0x4c, 0x13, 0xe0]);
    fixed(&mut rom, 0xe020, &[0x68, 0x68, 0x60]);
    fixed(&mut rom, 0xff00, &[0x48, 0x68, 0x40]);
    let r = analyze(&Image::new(&rom), &[], Config::default());
    assert!(has(&r, FIXED_SOURCE, 0xe022) && has(&r, FIXED_SOURCE, 0xe007));
    assert!(r.complete(), "{:?}", r.unresolved);
}

fn irq_counter(mask: u8) -> Vec<u8> {
    let mut rom = cart(2);
    fixed(&mut rom, 0xFFFE, &[0x00, 0xFE]);
    fixed(&mut rom, 0xFE00, &[0xE6, 0x12, 0x40]);
    fixed(
        &mut rom,
        0xE000,
        &[
            mask, 0xA9, 0x00, 0x85, 0x12, 0xA5, 0x12, 0xD0, 0x03, 0x4C, 0x05, 0xE0, 0x4C, 0x0C,
            0xE0,
        ],
    );
    rom
}

#[test]
fn ram_an_irq_handler_stores_to_is_not_known_after_a_sync_point() {
    let r = analyze(&Image::new(&irq_counter(0x58)), &[], Config::default());
    assert!(r.complete(), "{:?}", r.unresolved);
    assert!(has(&r, FIXED_SOURCE, 0xFE00));
    assert!(has(&r, FIXED_SOURCE, 0xE009));
    assert!(has(&r, FIXED_SOURCE, 0xE00C));
}

#[test]
fn ram_stays_known_while_irq_and_nmi_are_masked() {
    let r = analyze(&Image::new(&irq_counter(0x78)), &[], Config::default());
    assert!(r.complete(), "{:?}", r.unresolved);
    assert!(has(&r, FIXED_SOURCE, 0xE009));
    assert!(!has(&r, FIXED_SOURCE, 0xE00C));
}

/// Fill the selectable banks with live store pairs. The last bank also
/// supplies the fixed reset code, so its window loop stops halfway.
fn filled_banks(banks: usize) {
    let mut rom = cart(banks);
    for b in 0..banks {
        let n = if b + 1 == banks { 1023 } else { 2047 };
        for i in 0..n {
            banked(
                &mut rom,
                b,
                0x8000 + i * 8,
                &[
                    0xa9,
                    (b as u8).wrapping_add(i as u8),
                    0x85,
                    0x1a,
                    0x49,
                    i as u8,
                    0x85,
                    0x1b,
                ],
            );
        }
        banked(&mut rom, b, 0x8000 + n * 8, &[0x4c, 0x10, 0xe0]);
    }
    fixed(
        &mut rom,
        0xe000,
        &[0xa5, 0x10, 0x8d, 0x26, 0x20, 0x4c, 0x00, 0x80],
    );
    fixed(&mut rom, 0xe010, &[0x4c, 0x10, 0xe0]);
    let r = analyze(&Image::new(&rom), &[], Config::default());
    assert!(r.complete());
    assert_eq!(r.banks.len(), banks);
    assert_eq!(r.all_banks.len(), 1);
    assert_eq!(
        r.code.len(),
        (banks - 1) * (2047 * 4 + 1) + 1023 * 4 + 1 + 5
    );

    assert_eq!(r.all_banks, std::collections::BTreeSet::from([0x8000]));
    assert!(r.returns.is_empty());
    assert!(r.steps <= r.code.len() + banks + 4);
    for b in 0..banks {
        assert!(has(&r, b as u32, 0x8000));
        assert!(has(
            &r,
            b as u32,
            if b + 1 == banks { 0x9ff8 } else { 0xbff8 }
        ));
    }
}

#[test]
fn every_selector_bank_is_walked() {
    filled_banks(8);
}

#[test]
fn every_bank_of_the_largest_accepted_image_is_walked() {
    filled_banks(32);
}
fn irq_call(known: bool, inside: bool, latch: bool) -> Report {
    let mut rom = cart(2);
    fixed(&mut rom, 0xfffe, &[0x00, 0xfe]);
    let write: &[u8] = if latch {
        &[0xa9, 0x20, 0x8d, 0x26, 0x20]
    } else {
        &[0xa9, 0x20, 0x85, 0x12]
    };
    let mut irq = if known {
        vec![0xa2, 0xfc, 0x9a]
    } else {
        vec![]
    };
    irq.extend([0x20, 0x00, 0xfd]);
    if !inside {
        irq.extend(write);
    }
    irq.push(0x40);
    fixed(&mut rom, 0xfe00, &irq);
    let mut callee = if inside { write.to_vec() } else { vec![] };
    callee.push(0x60);
    fixed(&mut rom, 0xfd00, &callee);
    if latch {
        fixed(&mut rom, 0xe000, &[0x58, 0xea, 0x4c, 0x00, 0x80]);
    } else {
        fixed(
            &mut rom,
            0xe000,
            &[
                0x58, 0xa9, 0, 0x85, 0x12, 0xa5, 0x12, 0x8d, 0x26, 0x20, 0x4c, 0, 0x80,
            ],
        );
    }
    for bank in 0..2 {
        banked(&mut rom, bank, 0x8000, &[0x4c, 0, 0x80]);
    }
    analyze(&Image::new(&rom), &[], Config::default())
}
#[test]
fn irq_call_writes_in_the_callee_reach_the_bank_load() {
    for known in [true, false] {
        let r = irq_call(known, true, false);
        assert!(has(&r, 1, 0x8000), "known={known}");
    }
}
#[test]
fn irq_call_writes_after_the_return_reach_the_bank_load() {
    for known in [true, false] {
        let r = irq_call(known, false, false);
        assert!(has(&r, 1, 0x8000), "known={known}");
    }
}
#[test]
fn irq_call_writes_to_the_latch_change_the_window() {
    for known in [true, false] {
        for inside in [false, true] {
            let r = irq_call(known, inside, true);
            assert!(has(&r, 1, 0x8000), "known={known} inside={inside}");
        }
    }
}
fn indirect_nmi(handler: &[u8], enable: bool, clobber: bool) -> Report {
    let mut rom = cart(2);
    fixed(&mut rom, 0xfffa, &[0, 0xe1]);
    fixed(&mut rom, 0xe100, &[0x6c, 0x40, 0]);
    fixed(&mut rom, 0xe230, handler);
    let mut program = vec![0x78, 0xa9, 0x30, 0x85, 0x40, 0xa9, 0xe2, 0x85, 0x41, 0x58];
    if clobber {
        program.extend([0xad, 0x20, 0x20, 0x85, 0x40]);
    }
    program.extend([0xa9, u8::from(enable), 0x8d, 0x26, 0x20, 0x4c, 0x00, 0x80]);
    fixed(&mut rom, 0xe000, &program);
    for b in 0..2 {
        banked(&mut rom, b, 0x8000, &[0x4c, 0x00, 0x80]);
    }
    let r = analyze(&Image::new(&rom), &[], Config::default());
    assert!(
        r.unresolved
            .get(&Loc {
                src: FIXED_SOURCE,
                addr: 0xe100
            })
            .is_some_and(|m| m.contains(&Miss::Computed))
    );
    r
}

#[test]
fn an_indirect_interrupt_needs_a_live_pointer_and_a_balanced_leaf() {
    for body in [
        &[0xd0, 0x00, 0x40][..],
        &[0x20, 0x34, 0xe2, 0x40, 0x60],
        &[0x6c, 0x42, 0, 0x40],
        &[0x48, 0x40],
        &[0x48, 0x8d, 0xff, 1, 0x68, 0x40],
        &[0xa2, 1, 0x40],
    ] {
        assert!(!has(&indirect_nmi(body, true, false), FIXED_SOURCE, 0xe230));
    }
    let leaf = &[0x48, 0xad, 0x20, 0x20, 0x85, 0x30, 0x68, 0x40];
    for (enabled, clobbered) in [(false, false), (true, true), (true, false)] {
        let r = indirect_nmi(leaf, enabled, clobbered);
        assert_eq!(has(&r, FIXED_SOURCE, 0xe230), enabled && !clobbered);
        assert!(!has(&r, 1, 0x8000));
    }
}

#[test]
fn an_indirect_interrupt_can_change_the_bank() {
    let leaf = &[0x9c, 0x26, 0x20, 0x40];
    assert!(!has(&indirect_nmi(leaf, false, false), 1, 0x8000));
    assert!(has(&indirect_nmi(leaf, true, false), 1, 0x8000));
}

#[test]
fn irq_bank_change_at_a_window_sync_is_not_a_guest_selector_store() {
    let mut rom = cart(2);
    fixed(&mut rom, 0xfffe, &[0x00, 0xfe]);
    fixed(&mut rom, 0xfe00, &[0xa9, 0x20, 0x8d, 0x26, 0x20, 0x40]);
    fixed(&mut rom, 0xe000, &[0x78, 0x4c, 0, 0x80]);
    banked(&mut rom, 0, 0x8000, &[0x58]);
    for b in 0..2 {
        banked(&mut rom, b, 0x8001, &[0x4c, 1, 0x80]);
    }
    let r = analyze(&Image::new(&rom), &[], Config::default());
    assert!(has(&r, 1, 0x8001), "{:?}", r.unresolved);
    assert!(r.complete());
}

#[test]
fn a_known_jump_store_and_a_transfer_to_it_find_one_ram_instruction() {
    let mut rom = cart(1);
    fixed(
        &mut rom,
        0xE000,
        &[
            0xA9, 0x4C, 0x85, 0x60, 0xAD, 0x20, 0x20, 0x85, 0x61, 0xA9, 0xE1, 0x85, 0x62, 0x20,
            0x60, 0, 0x4C, 0x10, 0xE0,
        ],
    );
    let trampoline = Loc {
        src: RAM_SOURCE,
        addr: 0x60,
    };
    let r = analyze(&Image::new(&rom), &[], Config::default());
    assert_eq!(r.code.get(&trampoline), Some(&vec![0x4C, 0, 0]));
    assert!(!has(&r, RAM_SOURCE, 0x61));
    assert!(has(&r, FIXED_SOURCE, 0xE010));
    fixed(&mut rom, 0xE003, &[0x63]);
    let r = analyze(&Image::new(&rom), &[], Config::default());
    assert!(!has(&r, RAM_SOURCE, 0x60) && !has(&r, RAM_SOURCE, 0x63));
    assert!(
        r.unresolved
            .values()
            .any(|v| v.contains(&Miss::NoCode(0x60)))
    );
}
fn stub_table() -> Vec<u8> {
    let mut rom = cart(1);
    fixed(
        &mut rom,
        0xe000,
        &[
            0xa5, 0x40, 0xf0, 0x20, 0x0a, 0xa8, 0xb9, 0x25, 0xe0, 0x8d, 0x10, 3, 0xc8, 0xb9, 0x25,
            0xe0, 0x8d, 0x11, 3, 0x6c, 0x10, 3,
        ],
    );
    fixed(&mut rom, 0xe016, &[0x20, 0, 0xd1, 0x4c, 0x24, 0xe0]);
    fixed(&mut rom, 0xe01c, &[0x80, 0xf8]);
    fixed(&mut rom, 0xe01e, &[0x20, 0x2b, 0xe0, 0x4c, 0x24, 0xe0]);
    fixed(&mut rom, 0xe024, &[0x60]);
    fixed(&mut rom, 0xe025, &[0x1c, 0xe0, 0x1e, 0xe0, 0x16, 0xe0]);
    for addr in [0xd100, 0xd200, 0xe02b] {
        fixed(&mut rom, addr, &[0x60, 0]);
    }
    rom
}

#[test]
fn a_permuted_table_covers_every_stub_before_it() {
    for reached in [false, true] {
        let mut rom = stub_table();
        let extra = if reached {
            fixed(&mut rom, 0xe01f, &[0, 0xd2]);
            &[0xe02b][..]
        } else {
            &[]
        };
        let r = analyze(&Image::new(&rom), extra, Config::default());
        assert!(has(&r, FIXED_SOURCE, 0xe01c));
        assert!(has(&r, FIXED_SOURCE, 0xe016));
        assert!(has(&r, FIXED_SOURCE, 0xe01e));
        assert!(has(&r, FIXED_SOURCE, 0xd100));
        assert!(has(&r, FIXED_SOURCE, 0xe02b));
        assert!((0xe025..0xe02b).all(|p| !has(&r, FIXED_SOURCE, p)));
        assert!(
            r.unresolved[&Loc {
                src: FIXED_SOURCE,
                addr: 0xe013
            }]
                .contains(&Miss::Computed)
        );
    }
}

#[test]
fn stub_tables_require_exact_coverage_and_an_independent_end() {
    for (addr, bytes) in [
        (0xe01c, &[0xea, 0xea][..]),
        (0xe025, &[0x17, 0xe0]),
        (0xe025, &[0x1e, 0xe0]),
        (0xe029, &[0, 0xd1]),
        (0xe01f, &[0, 0xd2]),
        (0xe01f, &[0x2a, 0xe0]),
        (0xe017, &[0x27, 0xe0]),
        (0xe017, &[0x10, 0x20]),
        (0xe01a, &[0x26, 0xe0]),
        (0xe01d, &[0xf9]),
        (0xe024, &[0xea]),
    ] {
        let mut rom = stub_table();
        fixed(&mut rom, addr, bytes);
        let r = analyze(&Image::new(&rom), &[], Config::default());
        for p in [0xe016, 0xe01c, 0xe01e] {
            assert!(!has(&r, FIXED_SOURCE, p), "{addr:x} {bytes:x?} -> {p:x}");
        }
    }
}

#[test]
fn a_reached_return_alone_does_not_imply_stub_dispatch() {
    let mut rom = stub_table();
    fixed(&mut rom, 0xfffc, &[0, 0xe1]);
    fixed(&mut rom, 0xe100, &[0x20, 0x2b, 0xe0, 0x4c, 0, 0xe0]);
    fixed(&mut rom, 0xe016, &[0xe8, 0x4c, 0x24, 0xe0]);
    fixed(&mut rom, 0xe027, &[0x16, 0xe0]);
    let r = analyze(&Image::new(&rom), &[], Config::default());
    assert!(has(&r, FIXED_SOURCE, 0xe016));
    assert!(has(&r, FIXED_SOURCE, 0xe01c));
    assert!(!has(&r, FIXED_SOURCE, 0xe01e));
}

fn returned_table() -> Vec<u8> {
    let mut rom = cart(2);
    fixed(&mut rom, 0xe000, &[0x4c, 0, 0x91]);
    banked(
        &mut rom,
        0,
        0x9100,
        &[
            0xad, 0x42, 0x03, 0xf0, 0x19, 0x0a, 0xaa, 0xbd, 0x16, 0x91, 0x8d, 0x21, 0x03, 0xbd,
            0x17, 0x91, 0x8d, 0x22, 0x03, 0x6c, 0x21, 0x03,
        ],
    );
    banked(
        &mut rom,
        0,
        0x9116,
        &[0x1f, 0x91, 0x1f, 0x91, 0x40, 0x91, 0x1e, 0x91],
    );
    banked(&mut rom, 0, 0x911e, &[0x60, 0xe8, 0x60]);
    banked(&mut rom, 0, 0x9140, &[0xc8, 0x60]);
    rom
}

#[test]
fn a_branch_to_the_last_vector_return_bounds_the_table() {
    let r = analyze(&Image::new(&returned_table()), &[], Config::default());
    assert!(has(&r, 0, 0x9140));
    assert!(has(&r, 0, 0x911f));
    assert!(!has(&r, 1, 0x9140));
    assert!((0x9116..0x911e).all(|p| !has(&r, 0, p)));
    assert!(
        r.unresolved[&Loc {
            src: 0,
            addr: 0x9113
        }]
            .contains(&Miss::Computed)
    );
}

#[test]
fn an_odd_first_offset_needs_the_matching_return_and_final_word() {
    for (p, value) in [
        (0x9103, 0xd0),
        (0x9104, 0x1a),
        (0x911e, 0xea),
        (0x911c, 0x1f),
        (0x9116, 0x21),
        (0x9118, 0x17),
        (0x9119, 0x01),
    ] {
        let mut rom = returned_table();
        banked(&mut rom, 0, p, &[value]);
        let r = analyze(&Image::new(&rom), &[], Config::default());
        assert!(!has(&r, 0, 0x9140), "{p:x}");
    }
}

fn wrapper_cart() -> Vec<u8> {
    let mut rom = cart(2);
    fixed(&mut rom, 0xfffa, &[0, 0xf1]);
    fixed(&mut rom, 0xf100, &[0x6c, 0x32, 0]);
    fixed(&mut rom, 0xf200, &[0x60]);
    fixed(
        &mut rom,
        0xe000,
        &[
            0x78, 0xea, 0xea, 0xea, 0xa9, 0x50, 0x85, 0x32, 0xa9, 0xe4, 0x85, 0x33, 0xea, 0xea,
            0xea, 0xea, 0xea, 0xa9, 1, 0x8d, 0x26, 0x20, 0x20, 0, 0xf2, 0x80, 0xfe,
        ],
    );
    fixed(
        &mut rom,
        0xe450,
        &[0x48, 0xda, 0x5a, 0xd0, 1, 0xea, 0x80, 0xe8],
    );
    fixed(&mut rom, 0xe440, &[0x20, 0, 0xf2, 0x7a, 0xfa, 0x68, 0x40]);
    rom
}

fn wrapper_report(rom: &[u8]) -> Report {
    let r = analyze(&Image::new(rom), &[], Config::default());
    assert!(
        r.unresolved[&Loc {
            src: FIXED_SOURCE,
            addr: 0xf100
        }]
            .contains(&Miss::Computed)
    );
    assert!(!r.ambient_returns && !r.truncated);
    r
}

#[test]
fn wrapper_joins_before_a_backward_call_tail() {
    let r = wrapper_report(&wrapper_cart());
    for addr in [
        0xe450, 0xe451, 0xe452, 0xe453, 0xe455, 0xe456, 0xe440, 0xe443, 0xe444, 0xe445, 0xe446,
    ] {
        assert!(
            has(&r, FIXED_SOURCE, addr),
            "missing wrapper start {addr:x}"
        );
    }
    assert!(r.returns.contains(&Loc {
        src: FIXED_SOURCE,
        addr: 0xe443
    }));
    assert!(r.switches.is_empty());
}

#[test]
fn wrapper_refuses_bad_paths_atomically() {
    for (site, bytes) in [
        (0xe455, &[0x7a][..]),
        (0xe443, &[0xfa, 0x7a]),
        (0xe443, &[0x8d, 0x26, 0x20, 0x7a, 0xfa, 0x68, 0x40]),
        (0xe443, &[0x8d, 0x42, 1, 0x7a, 0xfa, 0x68, 0x40]),
        (0xe443, &[0x91, 0x42, 0x7a, 0xfa, 0x68, 0x40]),
        (0xe440, &[0x20, 0x10, 0xf2]),
        (0xe440, &[0x20, 0, 0x82]),
        (0xe453, &[0xd0, 0xfe]),
        (0xe453, &[0xd0, 2]),
        (0xe453, &[0x6c, 0x32, 0]),
        (0xe446, &[0x60]),
        (0xe00c, &[0xad, 0x20, 0x20, 0x85, 0x32]),
        (0xe00c, &[0x64, 0x33]),
        (0xe006, &[0x85, 0x31]),
        (0xe004, &[0xa2, 0x50, 0x86, 0x32]),
        (0xe443, &[0x9d, 0, 0x20, 0x7a, 0xfa, 0x68, 0x40]),
    ] {
        let mut rom = wrapper_cart();
        fixed(&mut rom, site, bytes);
        fixed(&mut rom, 0xf210, &[0x60]);
        let r = wrapper_report(&rom);
        assert!(
            !has(&r, FIXED_SOURCE, 0xe450),
            "accepted edit at {site:x}: {bytes:x?}"
        );
        assert!(!has(&r, FIXED_SOURCE, 0xe440));
    }
}

#[test]
fn wrapper_respects_each_vector_mask() {
    for (irq, enabled, cli, expected) in [
        (false, true, false, true),
        (false, false, true, false),
        (true, true, false, false),
        (true, false, true, true),
    ] {
        let mut rom = wrapper_cart();
        if irq {
            fixed(&mut rom, 0xfffa, &[0, 0xff]);
            fixed(&mut rom, 0xfffe, &[0, 0xf1]);
        }
        if cli {
            fixed(&mut rom, 0xe010, &[0x58]);
        }
        fixed(&mut rom, 0xe012, &[u8::from(enabled)]);
        let r = wrapper_report(&rom);
        assert_eq!(has(&r, FIXED_SOURCE, 0xe450), expected);
    }
}

#[test]
fn wrapper_rejects_an_install_on_a_guessed_bank() {
    let mut rom = wrapper_cart();
    let program = rom[BANK + 0x2004..BANK + 0x201b].to_vec();
    fixed(
        &mut rom,
        0xe004,
        &[0xad, 0x20, 0x20, 0x8d, 0x26, 0x20, 0x4c, 0, 0x80],
    );
    banked(&mut rom, 0, 0x8000, &program);
    banked(&mut rom, 1, 0x8000, &[0x80, 0xfe]);
    let r = wrapper_report(&rom);
    assert!(r.all_banks.contains(&0x8000));
    assert!(has(&r, FIXED_SOURCE, 0xf200));
    assert!(!has(&r, FIXED_SOURCE, 0xe450));
}

#[test]
fn wrappers_share_a_tail_with_decimal_arithmetic() {
    let mut rom = wrapper_cart();
    fixed(
        &mut rom,
        0xe016,
        &[
            0xa9, 0x70, 0x85, 0x32, 0xa9, 0xe4, 0x85, 0x33, 0x20, 0, 0xf2, 0x80, 0xfe,
        ],
    );
    fixed(&mut rom, 0xe470, &[0x48, 0x69, 3, 0xda, 0x5a, 0x80, 0xc9]);
    let r = wrapper_report(&rom);
    for addr in [0xe450, 0xe470, 0xe471, 0xe440, 0xe446] {
        assert!(
            has(&r, FIXED_SOURCE, addr),
            "missing shared wrapper start {addr:x}"
        );
    }
}
