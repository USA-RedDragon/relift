use relift_sms_analyze::{Config, Report, UnresolvedKind, analyze};
use relift_sms_formats::MapperKind;

const RESET_TARGET: u16 = 0x2040;
const IRQ_TARGET: u16 = 0x2150;
const JUMP: u16 = 17;

#[derive(Clone, Copy)]
enum Writer {
    Disabled,
    Known,
    Opaque,
}

fn fixture(writer: Writer) -> Report {
    let mut rom = vec![0xFF; 0x8000];
    let boot = [
        0xF3,
        0x31,
        0xF0,
        0xDF,
        0xED,
        0x56,
        0x21,
        0x40,
        0x20,
        0x22,
        0x00,
        0xC1,
        if matches!(writer, Writer::Disabled) {
            0x00
        } else {
            0xFB
        },
        0x00,
        0x2A,
        0x00,
        0xC1,
        0xE9,
    ];
    rom[..boot.len()].copy_from_slice(&boot);
    let irq = match writer {
        Writer::Disabled | Writer::Known => {
            vec![0xE5, 0x21, 0x50, 0x21, 0x22, 0, 0xC1, 0xE1, 0xED, 0x4D]
        }
        Writer::Opaque => vec![
            0xE5, 0xDB, 0xDC, 0x67, 0xDB, 0xDC, 0x6F, 0x22, 0, 0xC1, 0xE1, 0xED, 0x4D,
        ],
    };
    rom[0x38..0x38 + irq.len()].copy_from_slice(&irq);
    for at in [RESET_TARGET, IRQ_TARGET, 0x2050, 0x2140] {
        let at = usize::from(at);
        rom[at..at + 2].copy_from_slice(&[0x18, 0xFE]);
    }
    let report = analyze(&rom, Config::new(MapperKind::None, false));
    assert!(!report.stats.truncated);
    report
}

fn found(report: &Report, address: u16) -> bool {
    report.instructions.keys().any(|loc| loc.addr == address)
}

fn jump_unresolved(report: &Report) -> bool {
    report
        .unresolved
        .iter()
        .any(|(loc, reasons)| loc.addr == JUMP && reasons.contains(&UnresolvedKind::Jump))
}

#[test]
fn im1_word_writer_retains_real_targets_without_mixing_the_stores() {
    let concrete = fixture(Writer::Disabled);
    assert!(found(&concrete, RESET_TARGET));
    assert!(!found(&concrete, 0x38));
    assert!(!found(&concrete, IRQ_TARGET));
    assert!(!jump_unresolved(&concrete));

    let finite = fixture(Writer::Known);
    assert!(found(&finite, 0x38));
    assert!(found(&finite, RESET_TARGET));
    assert!(
        found(&finite, IRQ_TARGET),
        "the IRQ-written pointer target must survive replay"
    );
    assert!(
        !found(&finite, 0x2050) && !found(&finite, 0x2140),
        "complete IRQ pointer writes must not invent mixed-byte targets"
    );
    assert!(!jump_unresolved(&finite));
}

#[test]
fn foreground_byte_store_after_irq_preserves_the_reachable_mixed_word() {
    let mut rom = vec![0xFF; 0x8000];
    let boot = [
        0xF3, 0x31, 0xF0, 0xDF, 0xED, 0x56, 0x21, 0x40, 0x20, 0x22, 0x00, 0xC1, 0xFB, 0x00, 0x3E,
        0x40, 0x32, 0x00, 0xC1, 0x2A, 0x00, 0xC1, 0xE9,
    ];
    let irq = [0xE5, 0x21, 0x50, 0x21, 0x22, 0, 0xC1, 0xE1, 0xED, 0x4D];
    rom[..boot.len()].copy_from_slice(&boot);
    rom[0x38..0x38 + irq.len()].copy_from_slice(&irq);
    for at in [RESET_TARGET, IRQ_TARGET, 0x2050, 0x2140] {
        let at = usize::from(at);
        rom[at..at + 2].copy_from_slice(&[0x18, 0xFE]);
    }
    let report = analyze(&rom, Config::new(MapperKind::None, false));
    assert!(!report.stats.truncated);
    assert!(found(&report, 0x38) && found(&report, RESET_TARGET) && found(&report, IRQ_TARGET));
    assert!(
        found(&report, 0x2140),
        "foreground byte store can preserve the IRQ-written high byte"
    );
}

#[test]
fn a_word_read_does_not_erase_the_preceding_compare() {
    let mut rom = vec![0xFF; 0x8000];
    let boot = [
        0xF3, 0x31, 0xF0, 0xDF, 0xED, 0x56, 0x21, 0x40, 0x00, 0x22, 0x00, 0xC1, 0xFB, 0x00, 0xDB,
        0xDC, 0xFE, 0x20, 0x2A, 0x00, 0xC1, 0x20, 0x02, 0x67, 0xE9, 0x18, 0xFE,
    ];
    let irq = [0xE5, 0x21, 0x50, 0x00, 0x22, 0, 0xC1, 0xE1, 0xED, 0x4D];
    rom[..boot.len()].copy_from_slice(&boot);
    rom[0x38..0x38 + irq.len()].copy_from_slice(&irq);
    for at in [0x2040, 0x2050] {
        rom[at..at + 2].copy_from_slice(&[0x18, 0xFE]);
    }
    let report = analyze(&rom, Config::new(MapperKind::None, false));
    assert!(!report.stats.truncated);
    assert!(found(&report, 0x38) && found(&report, RESET_TARGET));
    assert!(
        found(&report, 0x2050),
        "word alternatives must preserve the preceding compare"
    );
}

#[test]
fn tracking_complete_words_does_not_exhaust_byte_fact_growth() {
    let mut rom = vec![0xFF; 0x8000];
    let boot = [
        0xF3, 0x31, 0xF0, 0xDF, 0xED, 0x56, 0x21, 0x40, 0x20, 0x22, 0x00, 0xC1, 0xFB, 0x00, 0x3A,
        0x00, 0xC1, 0x6F, 0x26, 0x20, 0xE9,
    ];
    let mut irq = vec![0xE5];
    for low in 0x41..=0x45 {
        irq.extend([0x21, low, 0x20, 0x22, 0x00, 0xC1]);
    }
    irq.extend([0xE1, 0xED, 0x4D]);
    rom[..boot.len()].copy_from_slice(&boot);
    rom[0x38..0x38 + irq.len()].copy_from_slice(&irq);
    rom[0x2040..0x2048].copy_from_slice(&[0xC9, 0xC9, 0xC9, 0xC9, 0xC9, 0x18, 0xFE, 0xC9]);
    let report = analyze(&rom, Config::new(MapperKind::None, false));
    assert!(!report.stats.truncated);
    assert!(found(&report, 0x38) && found(&report, RESET_TARGET));
    assert!(
        found(&report, 0x2045),
        "last known IRQ write must survive byte fact growth"
    );
}

#[test]
fn reading_an_irq_word_in_a_loop_does_not_force_early_state_widening() {
    let mut rom = vec![0xFF; 0x8000];
    let boot = [
        0xF3, 0x31, 0xF0, 0xDF, 0xED, 0x56, 0x21, 0x40, 0x20, 0x22, 0x00, 0xC1, 0xFB, 0x00, 0x3A,
        0x02, 0xC1, 0x6F, 0x26, 0x20, 0xE9,
    ];
    let irq = [
        0xE5, 0x21, 0x50, 0x21, 0x22, 0x00, 0xC1, 0x3E, 0x60, 0x32, 0x02, 0xC1, 0xE1, 0xED, 0x4D,
    ];
    let counted = [
        0xF3, 0x06, 32, 0x2A, 0, 0xC1, 0x10, 0xFB, 0x26, 0x30, 0x68, 0xE9,
    ];
    rom[..boot.len()].copy_from_slice(&boot);
    rom[0x38..0x38 + irq.len()].copy_from_slice(&irq);
    rom[0x2060..0x2060 + counted.len()].copy_from_slice(&counted);
    rom[0x3000..0x3002].copy_from_slice(&[0x18, 0xFE]);
    let report = analyze(&rom, Config::new(MapperKind::None, false));
    assert!(!report.stats.truncated);
    assert!(found(&report, 0x38) && found(&report, 0x2060));
    assert!(
        found(&report, 0x3000),
        "the counted loop must reach its concrete exit"
    );
}

#[test]
fn paired_jump_keeps_a_precise_state_at_an_already_widened_target() {
    let mut rom = vec![0xFF; 0x8000];
    let boot = [
        0xF3, 0x31, 0xF0, 0xDF, 0xED, 0x56, 0x21, 0x60, 0x20, 0x22, 0x00, 0xC1, 0xFB, 0x00, 0x3A,
        0x02, 0xC1, 0xB7, 0xC2, 0, 1, 0x18, 0xFE,
    ];
    let irq = [
        0xE5, 0x21, 0x50, 0x20, 0x22, 0x00, 0xC1, 0x3E, 1, 0x32, 0x02, 0xC1, 0xE1, 0xED, 0x4D,
    ];
    let mut code = vec![0xF3];
    for count in 1..=32 {
        code.extend([0x06, count, 0xDB, 0xDC, 0xB7, 0xCA, 0x60, 0x20]);
    }
    code.extend([0x06, 0, 0xAF, 0x2A, 0, 0xC1, 0xE9]);
    rom[..boot.len()].copy_from_slice(&boot);
    rom[0x38..0x38 + irq.len()].copy_from_slice(&irq);
    rom[0x0100..0x0100 + code.len()].copy_from_slice(&code);
    rom[0x2050..0x2052].copy_from_slice(&[0x18, 0xFE]);
    rom[0x2060..0x2064].copy_from_slice(&[0x26, 0x30, 0x68, 0xE9]);
    for low in 0..=32 {
        rom[0x3000 + low] = 0xC9;
    }
    let report = analyze(&rom, Config::new(MapperKind::None, false));
    assert!(!report.stats.truncated);
    assert!(found(&report, 0x2060) && found(&report, 0x2050));
    assert!(
        found(&report, 0x3000),
        "IRQ word edge must preserve the precise zero counter"
    );
}

#[test]
fn opaque_im1_word_writer_does_not_assign_a_jump_target() {
    let opaque = fixture(Writer::Opaque);
    assert!(found(&opaque, 0x38));
    assert!(jump_unresolved(&opaque));
    assert!(!found(&opaque, IRQ_TARGET));
}
