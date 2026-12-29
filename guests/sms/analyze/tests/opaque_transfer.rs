use relift_sms_analyze::{CodeSrc, Config, Report, UnresolvedKind, analyze};
use relift_sms_formats::MapperKind;

const SITE: u16 = 0xC800;
const FALLTHROUGH: u16 = 0x0300;
const RELATIVE_TARGET: u16 = 0x0400;
const ABSOLUTE_TARGET: u16 = 0x0140;
const PADDED_TARGET: u16 = 0x0040;

#[derive(Clone, Copy)]
enum Byte {
    Known(u8),
    Opaque,
    Unwritten,
}

fn store(boot: &mut Vec<u8>, address: u16, byte: Byte) {
    match byte {
        Byte::Known(value) => boot.extend([0x3E, value]),
        Byte::Opaque => boot.extend([0xDB, 0xDC]),
        Byte::Unwritten => return,
    }
    let [lo, hi] = address.to_le_bytes();
    boot.extend([0x32, lo, hi]);
}

fn marker(boot: &mut Vec<u8>, site: u16, target: u16) {
    let [lo, hi] = target.to_le_bytes();
    for (offset, value) in [0xC3, lo, hi].into_iter().enumerate() {
        store(boot, site + offset as u16, Byte::Known(value));
    }
}

fn fixture(op: u8, operands: &[Byte], condition: Byte) -> Report {
    let mut rom = vec![0xFF; 0x8000];
    let mut boot = vec![0xF3, 0x31, 0xF0, 0xDF];
    let len = 1 + operands.len() as u16;
    store(&mut boot, SITE, Byte::Known(op));
    for (offset, &byte) in operands.iter().enumerate() {
        store(&mut boot, SITE + 1 + offset as u16, byte);
    }
    marker(&mut boot, SITE + len, FALLTHROUGH);
    marker(&mut boot, SITE + len + 0x10, RELATIVE_TARGET);
    match condition {
        Byte::Opaque => boot.extend([0xDB, 0xDC]),
        Byte::Known(value) => boot.extend([0x3E, value]),
        Byte::Unwritten => unreachable!(),
    }
    boot.extend([0x47, 0xB7, 0xC3, 0x00, 0xC8]);
    rom[..boot.len()].copy_from_slice(&boot);
    for addr in [FALLTHROUGH, RELATIVE_TARGET] {
        let start = usize::from(addr);
        rom[start..start + 2].copy_from_slice(&[0x18, 0xFE]);
    }
    for addr in [ABSOLUTE_TARGET, PADDED_TARGET] {
        let start = usize::from(addr);
        if matches!(op, 0xCD | 0xC4) {
            rom[start] = 0xC9;
        } else {
            rom[start..start + 2].copy_from_slice(&[0x18, 0xFE]);
        }
    }
    let report = analyze(&rom, Config::new(MapperKind::None, false));
    assert!(!report.stats.truncated);
    report
}

fn found(report: &Report, addr: u16) -> bool {
    report.instructions.keys().any(|loc| loc.addr == addr)
}

fn gap(report: &Report, expected: UnresolvedKind) -> bool {
    report
        .unresolved
        .iter()
        .any(|(loc, kinds)| loc.addr == SITE && kinds.contains(&expected))
}

fn check(op: u8, absolute: bool, conditional: bool, call: bool, false_value: u8) {
    let known = if absolute {
        vec![Byte::Known(0x40), Byte::Known(1)]
    } else {
        vec![Byte::Known(0x10)]
    };
    let opaque = if absolute {
        vec![Byte::Known(0x40), Byte::Opaque]
    } else {
        vec![Byte::Opaque]
    };
    let target = if absolute {
        ABSOLUTE_TARGET
    } else {
        RELATIVE_TARGET
    };
    let expected = if call {
        UnresolvedKind::Call
    } else {
        UnresolvedKind::Jump
    };
    let concrete = fixture(op, &known, Byte::Known(2));
    assert!(
        found(&concrete, target),
        "concrete {op:02X} must reach its known target"
    );
    assert_eq!(found(&concrete, FALLTHROUGH), call);
    assert!(!gap(&concrete, expected));
    if conditional {
        let not_taken = fixture(op, &opaque, Byte::Known(false_value));
        assert!(found(&not_taken, FALLTHROUGH));
        assert!(!gap(&not_taken, expected));
    }
    let report = fixture(op, &opaque, Byte::Opaque);
    assert!(report.instructions.iter().any(|(loc, &len)| {
        loc.addr == SITE
            && usize::from(len) == opaque.len() + 1
            && matches!(loc.src, CodeSrc::Ram { .. })
    }));
    assert!(
        gap(&report, expected),
        "opaque transfer {op:02X} must report only the unresolved target"
    );
    assert_eq!(found(&report, FALLTHROUGH), conditional || call);
    assert!(!found(&report, PADDED_TARGET));
    assert!(!found(&report, target));
}

#[test]
fn conditional_absolute_jump_preserves_fallthrough() {
    check(0xC2, true, true, false, 0);
}

#[test]
fn conditional_relative_jump_preserves_fallthrough() {
    check(0x20, false, true, false, 0);
}

#[test]
fn unconditional_relative_jump_does_not_invent_fallthrough() {
    check(0x18, false, false, false, 0);
}

#[test]
fn djnz_preserves_fallthrough_when_the_counter_is_unknown() {
    check(0x10, false, true, false, 1);
}

#[test]
fn unconditional_call_preserves_its_return_site() {
    check(0xCD, true, false, true, 0);
}

#[test]
fn conditional_call_preserves_its_return_site() {
    check(0xC4, true, true, true, 0);
}

#[test]
fn conditional_absolute_jump_defers_the_unwritten_high_byte() {
    let report = fixture(0xC2, &[Byte::Opaque, Byte::Unwritten], Byte::Opaque);
    assert!(
        gap(&report, UnresolvedKind::RamUnknown),
        "opaque low byte must not hide the unwritten high byte"
    );
    assert!(!found(&report, SITE));
}

#[test]
fn opaque_taken_calls_preserve_the_known_return_address_push() {
    for op in [0xCD, 0xC4] {
        for (high, opaque) in [(Byte::Known(1), false), (Byte::Opaque, true)] {
            let mut rom = vec![0xFF; 0x8000];
            let mut boot = vec![0xF3, 0x31, 0xF0, 0xDF];
            store(&mut boot, 0xDFEE, Byte::Known(0xA5));
            for (offset, value) in [Byte::Known(op), Byte::Known(0x40), high]
                .into_iter()
                .enumerate()
            {
                store(&mut boot, SITE + offset as u16, value);
            }
            let after = [
                0x3A, 0xEE, 0xDF, 0xFE, 0x03, 0xCA, 0x00, 0x03, 0xC3, 0x00, 0x05,
            ];
            for (offset, value) in after.into_iter().enumerate() {
                store(&mut boot, SITE + 3 + offset as u16, Byte::Known(value));
            }
            boot.extend([0x3E, 1, 0xB7, 0xC3, 0x00, 0xC8]);
            rom[..boot.len()].copy_from_slice(&boot);
            rom[0x0140] = 0xC9;
            rom[0x0300..0x0302].copy_from_slice(&[0x18, 0xFE]);
            rom[0x0500..0x0502].copy_from_slice(&[0x18, 0xFE]);
            let report = analyze(&rom, Config::new(MapperKind::None, false));
            assert!(!report.stats.truncated);
            assert_eq!(gap(&report, UnresolvedKind::Call), opaque);
            assert!(found(&report, SITE + 3));
            assert!(
                found(&report, FALLTHROUGH),
                "return address push must reach the post-call guard: {op:02X}"
            );
            assert!(
                !found(&report, 0x0500),
                "stale stack byte at post-call guard: {op:02X}"
            );
        }
    }
}

#[test]
fn ignored_index_prefixes_do_not_make_opaque_operands_concrete() {
    for prefix in [0xDD, 0xFD] {
        let mut rom = vec![0xFF; 0x8000];
        let mut boot = vec![0xF3, 0x31, 0xF0, 0xDF];
        for (offset, value) in [
            Byte::Known(prefix),
            Byte::Known(0xC2),
            Byte::Known(0x40),
            Byte::Opaque,
        ]
        .into_iter()
        .enumerate()
        {
            store(&mut boot, SITE + offset as u16, value);
        }
        marker(&mut boot, SITE + 4, FALLTHROUGH);
        boot.extend([0xDB, 0xDC, 0xB7, 0xC3, 0x00, 0xC8]);
        rom[..boot.len()].copy_from_slice(&boot);
        rom[0x0040..0x0042].copy_from_slice(&[0x18, 0xFE]);
        rom[0x0300..0x0302].copy_from_slice(&[0x18, 0xFE]);
        let report = analyze(&rom, Config::new(MapperKind::None, false));
        assert!(!report.stats.truncated);
        assert!(found(&report, FALLTHROUGH));
        assert!(
            report
                .instructions
                .iter()
                .any(|(loc, &len)| loc.addr == SITE && len == 4)
        );
        assert!(
            gap(&report, UnresolvedKind::Jump),
            "ignored index prefix must leave the opaque target unresolved: {prefix:02X}"
        );
        assert!(!found(&report, PADDED_TARGET));
    }
}
