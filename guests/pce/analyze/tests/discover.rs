//! Discovery on synthetic HuCards built here (hand-assembled HuC6280),
//! never game data: MPR setup at reset and a call into a second bank, the
//! interrupt vectors, the SF2 window, a bounded `JMP (abs,X)` table, a jump
//! through an MPR set from an unknown value, code in work RAM, and the same
//! on the SuperGrafx.

use relift_pce_analyze::{CodeSrc, Config, Report, UnresolvedKind, Vector, analyze as discover};
use relift_pce_formats::{Mapper, System};

const BANK: usize = 0x2000;

/// `$FF` with code at `(image offset, bytes)` and the vector table of bank
/// 0 (IRQ2, IRQ1, TIMER, NMI, RESET).
fn card(banks: usize, code: &[(usize, &[u8])], vectors: [u16; 5]) -> Vec<u8> {
    let mut rom = vec![0xFFu8; banks * BANK];
    for (at, bytes) in code {
        rom[*at..*at + bytes.len()].copy_from_slice(bytes);
    }
    for (i, v) in vectors.iter().enumerate() {
        rom[BANK - 10 + i * 2..BANK - 8 + i * 2].copy_from_slice(&v.to_le_bytes());
    }
    rom
}

/// Bank 0 at `$E000`: an offset into bank 0 of logical `a`.
fn e(a: u16) -> usize {
    usize::from(a - 0xE000)
}

/// SEI, CSH, MPR0 = `$FF`, MPR1 = `ram`, S = `$FF`.
fn setup(ram: u8) -> Vec<u8> {
    vec![
        0x78, 0xD4, 0xA9, 0xFF, 0x53, 0x01, 0xA9, ram, 0x53, 0x02, 0xA2, 0xFF, 0x9A,
    ]
}

const HALT: [u8; 2] = [0x80, 0xFE];

fn plain(r: &[u8]) -> Report {
    analyze(r, Config::new(Mapper::Plain, System::Pce))
}

fn reset_and_call(system: System, ram: u8) -> Report {
    let mut main = setup(ram);
    main.extend([0xA9, 0x03, 0x53, 0x04, 0x20, 0x00, 0x40]);
    main.extend(HALT);
    let rom = card(
        8,
        &[(0, &main), (3 * BANK, &[0xA9, 0x01, 0x60])],
        [0xE000; 5],
    );
    analyze(&rom, Config::new(Mapper::Plain, system))
}

fn check_reset_and_call(r: &Report) {
    assert!(r.unresolved.is_empty(), "{:x?}", r.unresolved);
    assert!(r.found(0x0000), "the reset handler at physical 0");
    let (loc, insn) = r.at(0x6000).next().expect("the call into bank 3");
    assert_eq!(loc.logical, 0x4000);
    assert_eq!(
        loc.src,
        CodeSrc::Rom {
            offset: 3 * BANK as u32
        }
    );
    assert!(
        insn.forms
            .iter()
            .all(|m| m[2] == Some(3) && m[7] == Some(0))
    );
    assert!(r.found(0x0002 + 0x0B + 7), "the instruction after the call");
    assert!(r.entries.iter().any(|l| l.phys == 0x6000));
    assert!(
        !r.found(0x4000),
        "bank 2 is not code: MPR2 holds 3 at the call"
    );
}

#[test]
fn interrupt_roots_keep_a_pushed_return_to_unwritten_ram() {
    let mut main = setup(0xf8);
    main.extend([0x58, 0xa9, 0x21, 0x48, 0xa9, 0xff, 0x48, 0x60]);
    let rom = card(
        4,
        &[(0, &main), (e(0xe100), &[0x40])],
        [0xe100, 0xe100, 0xe100, 0xe100, 0xe000],
    );
    let r = plain(&rom);
    assert!(!r.stats.truncated && r.found(0x100));
    assert!(
        r.unresolved
            .iter()
            .any(|(s, m)| s.logical == 0x2200 && m.contains(&UnresolvedKind::RamUnknown)),
        "{:x?}",
        r.unresolved
    );
}

#[test]
fn reset_maps_a_second_bank_with_tam_and_calls_into_it() {
    check_reset_and_call(&reset_and_call(System::Pce, 0xF8));
}

#[test]
fn the_supergrafx_takes_the_same_path_with_ram_in_another_bank() {
    check_reset_and_call(&reset_and_call(System::SuperGrafx, 0xF9));
}

#[test]
fn every_interrupt_vector_is_a_root_once_interrupts_are_enabled() {
    let mut main = setup(0xF8);
    main.push(0x58);
    main.extend(HALT);
    let rti = [0x40];
    let rom = card(
        4,
        &[
            (0, &main),
            (e(0xE100), &rti),
            (e(0xE110), &rti),
            (e(0xE120), &rti),
            (e(0xE130), &rti),
        ],
        [0xE130, 0xE100, 0xE110, 0xE120, 0xE000],
    );
    let r = plain(&rom);
    assert!(r.unresolved.is_empty(), "{:x?}", r.unresolved);
    for (v, phys) in [
        (Vector::Irq1, 0x100),
        (Vector::Timer, 0x110),
        (Vector::Nmi, 0x120),
        (Vector::Irq2, 0x130),
        (Vector::Reset, 0x000),
    ] {
        let set = r.vectors.get(&v).unwrap_or_else(|| panic!("{v:?} reached"));
        assert!(set.iter().any(|(l, _)| l.phys == phys), "{v:?}: {set:x?}");
        assert!(r.found(phys), "{v:?} handler found");
    }
    let irq = r.vectors[&Vector::Irq1].iter().next().expect("one");
    assert_eq!(irq.1[0], Some(0xFF), "taken in the context reset set up");
    assert_eq!(irq.1[1], Some(0xF8));
}

#[test]
fn the_sf2_window_picks_the_bank_a_call_runs_in() {
    let banks = 2_621_440 / BANK;
    let mut main = setup(0xF8);
    main.extend([0xA9, 0x40, 0x53, 0x04, 0x8D, 0xF1, 0xFF, 0x20, 0x00, 0x40]);
    main.extend(HALT);
    let window1 = (0x40 + 0x40) * BANK;
    let rom = card(
        banks,
        &[(0, &main), (window1, &[0xA9, 0x00, 0x60])],
        [0xE000; 5],
    );
    let r = analyze(&rom, Config::new(Mapper::StreetFighter2, System::Pce));
    assert!(r.unresolved.is_empty(), "{:x?}", r.unresolved);
    let (loc, _) = r.at(0x80000).next().expect("code in bank $40");
    assert_eq!(
        loc.src,
        CodeSrc::Rom {
            offset: window1 as u32
        }
    );
    assert_eq!(r.windows.iter().copied().collect::<Vec<_>>(), [1]);
    assert!(
        r.rom_bytes().contains(&(window1 as u32)),
        "the window 1 bytes are code"
    );
    assert!(!r.rom_bytes().contains(&(0x40 * BANK as u32)));
}

#[test]
fn a_bounded_jmp_abs_x_table_gives_every_target_and_nothing_more() {
    let mut main = setup(0xF8);
    main.extend([
        0xA5, 0x10, 0xC9, 0x03, 0xB0, 0x05, 0x0A, 0xAA, 0x7C, 0x80, 0xE0,
    ]);
    main.extend(HALT);
    let table: Vec<u8> = [0xE200u16, 0xE210, 0xE220, 0xE230]
        .iter()
        .flat_map(|t| t.to_le_bytes())
        .collect();
    let rom = card(
        4,
        &[
            (0, &main),
            (e(0xE080), &table),
            (e(0xE200), &HALT),
            (e(0xE210), &HALT),
            (e(0xE220), &HALT),
            (e(0xE230), &HALT),
        ],
        [0xE000; 5],
    );
    let r = plain(&rom);
    assert!(r.unresolved.is_empty(), "{:x?}", r.unresolved);
    for t in [0x200, 0x210, 0x220] {
        assert!(r.found(t), "{t:x}");
        assert!(r.entries.iter().any(|l| l.phys == t));
    }
    assert!(!r.found(0x230), "index 3 fails the compare");
}

#[test]
fn a_jump_through_an_mpr_set_from_an_unknown_value_is_reported() {
    let mut main = setup(0xF8);
    main.extend([0xA5, 0x10, 0x53, 0x04, 0x4C, 0x00, 0x40]);
    let rom = card(4, &[(0, &main)], [0xE000; 5]);
    let r = plain(&rom);
    let (site, kinds) = r.unresolved.iter().next().expect("a miss");
    assert_eq!(r.unresolved.len(), 1, "{:x?}", r.unresolved);
    assert_eq!(site.logical, 0x4000);
    assert_eq!(site.phys, None);
    assert_eq!(site.mprs[2], None);
    assert_eq!(site.mprs[0], Some(0xFF));
    assert!(kinds.contains(&UnresolvedKind::BankUnknown));
    assert!(r.rom_bytes().len() < 64);
}

#[test]
fn a_jump_into_work_ram_with_unknown_bytes_is_reported_with_its_place() {
    let mut main = setup(0xF8);
    main.extend([0x4C, 0x00, 0x22]);
    let rom = card(4, &[(0, &main)], [0xE000; 5]);
    let r = plain(&rom);
    let (site, kinds) = r.unresolved.iter().next().expect("a miss");
    assert_eq!(site.logical, 0x2200);
    assert_eq!(site.phys, Some(0x1F_0200));
    assert!(kinds.contains(&UnresolvedKind::RamUnknown));
}

#[test]
fn code_stored_to_work_ram_is_found_with_its_bytes() {
    let mut main = setup(0xF8);
    main.extend([0xA9, 0x60, 0x8D, 0x00, 0x22, 0x20, 0x00, 0x22]);
    main.extend(HALT);
    let rom = card(4, &[(0, &main)], [0xE000; 5]);
    let r = plain(&rom);
    assert!(r.unresolved.is_empty(), "{:x?}", r.unresolved);
    let (loc, _) = r.at(0x1F_0200).next().expect("the RTS in RAM");
    assert_eq!(loc.src, CodeSrc::Ram { bytes: vec![0x60] });
    assert!(r.found(e(0xE000 + 13 + 8) as u32), "returns to ROM");
}

#[test]
fn a_report_is_the_same_on_every_run() {
    let a = reset_and_call(System::Pce, 0xF8);
    let b = reset_and_call(System::Pce, 0xF8);
    assert_eq!(a.instructions, b.instructions);
    assert_eq!(a.entries, b.entries);
    assert_eq!(a.vectors, b.vectors);
}

#[test]
fn a_zero_budget_counts_the_pending_reset_context() {
    let rom = card(4, &[(0, &HALT)], [0xE000; 5]);
    let mut config = Config::new(Mapper::Plain, System::Pce);
    config.budget = 0;
    let r = analyze(&rom, config);
    assert!(r.stats.truncated);
    assert_eq!(r.stats.runs, 0);
    assert_eq!(r.stats.steps, 0);
    assert_eq!(r.stats.keys, 1);
}

fn analyze(rom: &[u8], config: Config) -> Report {
    relift_discover::engine::agenda::check_order(
        || discover(rom, config),
        |a, b| {
            assert_eq!(a.instructions, b.instructions);
            assert_eq!(a.unresolved, b.unresolved);
        },
    )
}

#[test]
fn logical_table_offsets_wrap_before_page_selection() {
    use relift_pce_analyze::Abs;
    let offsets = Abs::of([0, 2, 4, 6]);
    let addresses = Abs::K(0xfffc).add(&offsets, 0xffff);
    assert_eq!(addresses, Abs::of([0xfffc, 0xfffe, 0, 2]));
    assert_eq!(addresses.shr(13), Abs::of([0, 7]));
}

#[test]
fn a_two_value_compare_partitions_both_sides() {
    let mut main = setup(0xF8);
    main.extend([0xA5, 0x10, 0xC9, 0x02, 0xB0, 0x02]);
    let low = main.len() as u32;
    main.extend([0x80, 0xFE, 0x80, 0xFE]);
    let r = plain(&card(4, &[(0, &main)], [0xE000; 5]));
    assert!(r.found(low));
    assert!(r.found(low + 2));
    assert!(r.stats.bounded > 0);
}

#[test]
fn a_known_byte_below_the_limit_excludes_the_high_branch() {
    let mut main = setup(0xF8);
    main.extend([0xA9, 0x01, 0xC9, 0x03, 0xB0, 0x02]);
    let low = main.len() as u32;
    main.extend([0x80, 0xFE, 0x80, 0xFE]);
    let r = plain(&card(4, &[(0, &main)], [0xE000; 5]));
    assert!(r.found(low));
    assert!(!r.found(low + 2));
}
