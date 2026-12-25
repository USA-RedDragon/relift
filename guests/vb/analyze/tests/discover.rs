//! Discovery on synthetic images: the homebrew program from the reset
//! vector and every vector slot (the ROM window and its mirror at the top
//! of the space, the timer handler, a jump table bounded by a compare), a
//! jump table whose index is not bounded, a jump into work RAM and a call
//! through a register nothing is known about, which are reported. Never
//! game data.

use relift_vb_analyze::{Config, UnresolvedKind, analyze};
use relift_vb_formats::asm::{Asm, cond};
use relift_vb_formats::synth::{self, Spec};

const LEN: usize = 0x1_0000;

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

#[test]
fn an_unbounded_jump_table_is_reported_not_guessed() {
    let rom = image(|a| {
        a.ld_b(0x10, 0, 20)
            .shl_i(2, 20)
            .movhi(0x0700, 20, 21)
            .ld_w(0x600, 21, 22)
            .jmp(22);
    });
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
    let rom = image(|a| {
        let top = a.here();
        a.ld_b(0x10, 0, 20)
            .cmp_i(2, 20)
            .b(cond::NL, top)
            .shl_i(2, 20)
            .movhi(0x0700, 20, 21)
            .ld_w(0x200, 21, 22)
            .jmp(22);
    });
    let mut rom = rom;
    let mut t = Asm::new(0x0700_0200);
    t.word(0xFFFF_0100).word(0x0700_0100);
    t.place(&mut rom);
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
    let rom = image(|a| {
        a.li(0x0500_0100, 10).jmp(10);
    });
    let r = analyze(&rom, Config::default());
    assert_eq!(
        r.count(&[UnresolvedKind::Ram]),
        1,
        "{}",
        r.unresolved_text()
    );
    let rom = image(|a| {
        a.ld_w(0, 0, 10).movea(0x10, 0, 31).jmp(10).halt();
    });
    let r = analyze(&rom, Config::default());
    assert_eq!(
        r.count(&[UnresolvedKind::Jump]),
        1,
        "{}",
        r.unresolved_text()
    );
}
