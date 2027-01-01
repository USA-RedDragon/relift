//! Discovery on synthetic images: the homebrew program from the reset
//! vector and every vector slot (the ROM window and its mirror at the top
//! of the space, the timer handler, a jump table bounded by a compare), a
//! jump table whose index is not bounded, a jump into work RAM and a call
//! through a register nothing is known about, which are reported. Never
//! game data.

use relift_vb_analyze::{Config, UnresolvedKind, analyze as discover};
use relift_vb_formats::asm::{Asm, cond};
use relift_vb_formats::synth::{self, Spec};

const LEN: usize = 0x1_0000;

#[test]
fn interrupt_store_can_change_a_saved_return() {
    let mut rom = image(|a| {
        a.li(0x0500_0000, 10)
            .li(0x0500_0100, 11)
            .ldsr(0, 5)
            .st_w(11, 0, 10)
            .jal(0xffff_0200)
            .jr(0xffff_0300);
    });
    Asm::new(0xffff_0200)
        .ld_w(0, 10, 31)
        .jmp(31)
        .place(&mut rom);
    Asm::new(0xffff_0300).jr(0xffff_0300).place(&mut rom);
    Asm::new(0xffff_fe10)
        .movhi(0x0500, 0, 16)
        .st_w(0, 0, 16)
        .reti()
        .place(&mut rom);
    let r = analyze(&rom, Config::default());
    assert!(!r.stats.truncated && r.instructions.contains_key(&0xffff_0204));
    assert_eq!(r.count(&[UnresolvedKind::Return]), 1, "{:?}", r.unresolved);
}

#[test]
fn the_homebrew_program_is_found_with_nothing_unresolved() {
    let rom = synth::homebrew(LEN);
    let r = analyze(&rom, Config::default());
    assert!(r.unresolved.is_empty(), "{}", r.unresolved_text());
    assert!(!r.stats.truncated);
    assert!(
        r.instructions.contains_key(&0xFFFF_FFF0),
        "reset in the mirror"
    );
    assert!(
        r.instructions.contains_key(&0x0700_0100),
        "main in the window"
    );
    assert!(
        r.instructions.contains_key(&0x0700_0400),
        "the timer handler"
    );
    let table: Vec<u32> = r.tables.values().flatten().copied().collect();
    assert_eq!(table.len(), 3, "{:x?}", r.tables);
    for t in &table {
        assert!(r.instructions.contains_key(t), "{t:#x}");
    }
    assert!(r.stats.bounded >= 1);
    for v in relift_vb_analyze::vector_roots() {
        assert!(r.instructions.contains_key(&v), "{v:#x}");
    }
    eprintln!(
        "[vb-discover] {} instructions, {} entries, {} steps",
        r.instructions.len(),
        r.entries.len(),
        r.stats.steps
    );
}

fn image(code: impl Fn(&mut Asm)) -> Vec<u8> {
    let mut rom = synth::rom(&Spec {
        len: LEN,
        ..Spec::default()
    });
    for v in relift_vb_analyze::vector_roots() {
        let mut a = Asm::new(v);
        a.reti();
        a.place(&mut rom);
    }
    let mut reset = Asm::new(0xFFFF_FFF0);
    reset.jr(0xFFFF_0100);
    reset.place(&mut rom);
    let mut a = Asm::new(0xFFFF_0100);
    code(&mut a);
    a.place(&mut rom);
    rom
}

fn unbounded() -> Vec<u8> {
    image(|a| {
        a.ld_b(0x10, 0, 20)
            .shl_i(2, 20)
            .movhi(0x0700, 20, 21)
            .ld_w(0x600, 21, 22)
            .jmp(22);
    })
}

fn bounded() -> Vec<u8> {
    let mut rom = image(|a| {
        let top = a.here();
        a.ld_b(0x10, 0, 20)
            .cmp_i(2, 20)
            .b(cond::NL, top)
            .shl_i(2, 20)
            .movhi(0x0700, 20, 21)
            .ld_w(0x200, 21, 22)
            .jmp(22);
    });
    let mut t = Asm::new(0x0700_0200);
    t.word(0xFFFF_0100).word(0x0700_0100);
    t.place(&mut rom);
    rom
}

fn ram() -> Vec<u8> {
    image(|a| {
        a.li(0x0500_0100, 10).jmp(10);
    })
}

fn unknown_call() -> Vec<u8> {
    image(|a| {
        a.ld_w(0, 0, 10).movea(0x10, 0, 31).jmp(10).halt();
    })
}

#[test]
fn an_unbounded_jump_table_is_reported_not_guessed() {
    let rom = unbounded();
    let r = analyze(&rom, Config::default());
    assert_eq!(
        r.count(&[UnresolvedKind::Jump]),
        1,
        "{}",
        r.unresolved_text()
    );
    assert!(r.unresolved.contains_key(&0xFFFF_010E));
}

#[test]
fn a_bounded_table_gives_each_target() {
    let rom = bounded();
    let r = analyze(&rom, Config::default());
    assert!(r.unresolved.is_empty(), "{}", r.unresolved_text());
    assert_eq!(
        r.tables.values().next().map(|s| s.len()),
        Some(2),
        "{:x?}",
        r.tables
    );
    assert!(r.instructions.contains_key(&0x0700_0100));
}

#[test]
fn a_jump_into_work_ram_and_an_unknown_call_are_reported() {
    let rom = ram();
    let r = analyze(&rom, Config::default());
    assert_eq!(
        r.count(&[UnresolvedKind::Ram]),
        1,
        "{}",
        r.unresolved_text()
    );
    let rom = unknown_call();
    let r = analyze(&rom, Config::default());
    assert_eq!(
        r.count(&[UnresolvedKind::Jump]),
        1,
        "{}",
        r.unresolved_text()
    );
}

fn cached() -> Vec<u8> {
    let mut rom = synth::homebrew(LEN);
    let mut reset = Asm::new(0xFFFF_FFF0);
    reset.mov_i(2, 1).ldsr(1, 24).li(0x0700_0100, 1).jmp(1);
    reset.place(&mut rom);
    rom
}

fn stray() -> Vec<u8> {
    let mut rom = synth::rom(&Spec {
        len: LEN,
        ..Spec::default()
    });
    let mut a = Asm::new(0xFFFF_FFF0);
    a.li(0x0500_0100, 10).jmp(10);
    a.place(&mut rom);
    rom
}

/// Adds 1 to the first byte of cartridge RAM, copies it to work RAM's first
/// byte and waits.
fn counter() -> Vec<u8> {
    let mut rom = synth::rom(&Spec {
        len: LEN,
        ..Spec::default()
    });
    let start = (0x1_0000_0000u64 - LEN as u64) as u32;
    let mut a = Asm::new(start);
    a.movhi(0x0600, 0, 10)
        .ld_b(0, 10, 11)
        .add_i(1, 11)
        .st_b(11, 0, 10)
        .movhi(0x0500, 0, 12)
        .st_b(11, 0, 12);
    let wait = a.here();
    a.halt().b(cond::R, wait);
    a.place(&mut rom);
    rom
}

/// Exact semantic output at 2469af500. Each run records its first PC and
/// one length digit per instruction. The input checksum is FNV-1a 64.
fn snapshot(name: &str, rom: &[u8]) -> String {
    use std::fmt::Write;

    let r = analyze(rom, Config::default());
    assert!(!r.stats.truncated, "{name}: incomplete walk");
    let checksum = rom.iter().fold(0xcbf29ce484222325u64, |h, b| {
        (h ^ u64::from(*b)).wrapping_mul(0x100000001b3)
    });
    let mut s = format!("{name} {} {checksum:016x}\n", rom.len());
    let mut next = None;
    for (pc, len) in r.instructions {
        if next != Some(pc) {
            if next.is_some() {
                s.push('\n');
            }
            write!(s, "code {pc:08x} ").unwrap();
        }
        assert!(matches!(len, 2 | 4));
        write!(s, "{len}").unwrap();
        next = Some(pc.wrapping_add(u32::from(len)));
    }
    s.push('\n');
    for pc in r.entries {
        writeln!(s, "entry {pc:08x}").unwrap();
    }
    for (site, targets) in r.tables {
        for dest in targets {
            writeln!(s, "edge {site:08x} {dest:08x}").unwrap();
        }
    }
    for (site, kinds) in r.unresolved {
        for kind in kinds {
            writeln!(s, "open {site:08x} {kind:?}").unwrap();
        }
    }
    s
}

#[test]
fn discovery_matches_the_frozen_cartridges() {
    let (steps, _) = synth::vsu_program(&synth::vsu_cases());
    let mut expected = include_str!("parity.txt").lines();
    for (name, rom) in [
        ("homebrew", synth::homebrew(LEN)),
        ("unbounded", unbounded()),
        ("bounded", bounded()),
        ("ram", ram()),
        ("unknown-call", unknown_call()),
        ("cached", cached()),
        ("stray", stray()),
        ("vsu", synth::vsu(LEN, &steps)),
        ("timing", synth::timing(LEN)),
        ("timing-hw", synth::timing_hw(LEN)),
        ("counter", counter()),
    ] {
        for line in snapshot(name, &rom).lines() {
            assert_eq!(Some(line), expected.next(), "{name}: discovery changed");
        }
    }
    assert_eq!(expected.next(), None, "missing discovery records");
}
fn callback(enabled: bool, inside: bool) {
    let mut rom = image(|a| {
        a.li(0x0500_0000, 10)
            .li(0xffff_0300, 11)
            .li(if enabled { 0 } else { 0x1000 }, 12)
            .ldsr(12, 5)
            .st_w(11, 0, 10)
            .jal(0xffff_0200);
        if !inside {
            a.ld_w(0, 10, 13).jmp(13);
        }
    });
    let mut callee = Asm::new(0xffff_0200);
    if inside {
        callee.ld_w(0, 10, 13).jmp(13);
    } else {
        callee.jmp(31);
    }
    callee.place(&mut rom);
    let mut irq = Asm::new(0xffff_fe10);
    irq.movhi(0x0500, 0, 16)
        .st_w(0, 0, 16)
        .reti()
        .place(&mut rom);
    Asm::new(0xffff_0300).jr(0xffff_0300).place(&mut rom);
    let r = analyze(&rom, Config::default());
    assert!(!r.stats.truncated);
    assert!(r.instructions.contains_key(&0xffff_fe18));
    assert_eq!(r.instructions.contains_key(&0xffff_0300), !enabled, "{r:?}");
    assert_eq!(r.count(&[UnresolvedKind::Jump]), usize::from(enabled));
}

#[test]
fn interrupt_writes_inside_a_callee() {
    callback(true, true);
    callback(false, true);
}

#[test]
fn interrupt_writes_after_a_callee() {
    callback(true, false);
    callback(false, false);
}
#[test]
fn unknown_link_without_a_caller_is_reported() {
    let rom = image(|a| {
        a.jmp(31);
    });
    let report = analyze(&rom, Config::default());
    assert_eq!(report.count(&[UnresolvedKind::Return]), 1);
}

#[test]
fn a_lost_link_still_returns_with_the_callers_registers() {
    let mut rom = image(|a| {
        a.li(0xffff_0300, 15).jal(0xffff_0200).jmp(15);
    });
    Asm::new(0xffff_0200).ld_w(0, 0, 31).jmp(31).place(&mut rom);
    Asm::new(0xffff_0300).jr(0xffff_0300).place(&mut rom);
    let report = analyze(&rom, Config::default());
    assert!(report.entries.contains(&0xffff_0200));
    assert!(report.instructions.contains_key(&0xffff_0300));
    assert!(report.unresolved.is_empty());
}

fn analyze(rom: &[u8], config: Config) -> relift_vb_analyze::Report {
    relift_discover::engine::agenda::check_order(
        || discover(rom, config),
        |a, b| {
            assert_eq!(a.instructions, b.instructions);
            assert_eq!(a.unresolved, b.unresolved);
        },
    )
}
