use std::collections::BTreeSet;

use relift_sms_analyze::{Config, Report, UnresolvedKind, analyze};
use relift_sms_formats::MapperKind;

const SITE: u16 = 0xC800;

fn patched_ram_jump(value: &[u8], nmi: bool, handler: &[u8]) -> Report {
    let mut rom = vec![0xFF; 0x8000];
    let mut boot = vec![
        0xF3, 0x31, 0xF0, 0xDF, 0x21, 0x00, 0x01, 0x11, 0x00, 0xC8, 0x01, 0x03, 0x00, 0xED, 0xB0,
    ];
    boot.extend_from_slice(value);
    boot.extend([0x6F, 0x26, 0x20, 0x22, 0x01, 0xC8, 0xC3, 0x00, 0xC8]);
    rom[..boot.len()].copy_from_slice(&boot);
    rom[0x66..0x66 + handler.len()].copy_from_slice(handler);
    rom[0x100..0x103].copy_from_slice(&[0xC3, 0x70, 0x20]);
    for at in [0x2040, 0x2050, 0x2070] {
        rom[at..at + 2].copy_from_slice(&[0x18, 0xFE]);
    }
    let report = analyze(&rom, Config::new(MapperKind::None, nmi));
    assert!(!report.stats.truncated);
    assert!(
        report
            .instructions
            .iter()
            .any(|(loc, &len)| loc.addr == SITE && len == 3)
    );
    report
}

fn targets(report: &Report) -> BTreeSet<u16> {
    report
        .instructions
        .keys()
        .filter(|loc| (0x2000..0x2100).contains(&loc.addr))
        .map(|loc| loc.addr)
        .collect()
}

fn unresolved(report: &Report) -> bool {
    report
        .unresolved
        .iter()
        .any(|(loc, kinds)| loc.addr == SITE && kinds.contains(&UnresolvedKind::Jump))
}

#[test]
fn a_finite_written_operand_reaches_exactly_its_two_targets() {
    for nmi in [false, true] {
        let report = patched_ram_jump(&[0xDB, 0xDC, 0xE6, 0x10, 0xF6, 0x40], nmi, &[0xED, 0x45]);
        assert_eq!(
            targets(&report),
            BTreeSet::from([0x2040, 0x2050]),
            "finite written RAM operand must reach both exact starts"
        );
        assert!(!unresolved(&report));
    }
}

#[test]
fn a_constant_written_operand_reaches_only_the_replacement() {
    let report = patched_ram_jump(&[0x3E, 0x40], false, &[]);
    assert_eq!(targets(&report), BTreeSet::from([0x2040]));
    assert!(!unresolved(&report));
}

#[test]
fn an_opaque_written_operand_does_not_invent_a_target() {
    let report = patched_ram_jump(&[0xDB, 0xDC], false, &[]);
    assert!(targets(&report).is_empty());
    assert!(unresolved(&report));
}

#[test]
fn a_late_opaque_nmi_write_leaves_the_live_jump_unresolved() {
    let report = patched_ram_jump(
        &[0xDB, 0xDC, 0xE6, 0x10, 0xF6, 0x40],
        true,
        &[0xDB, 0xDC, 0x67, 0x6F, 0x36, 0, 0xED, 0x45],
    );
    assert!(report.instructions.keys().any(|loc| loc.addr == 0x6A));
    assert!(
        unresolved(&report),
        "a late opaque NMI write must reopen the live RAM jump"
    );
}
