use relift_sms_analyze::{Config, Report, UnresolvedKind, analyze};
use relift_sms_formats::MapperKind;

fn report(boot: &[u8], nmi: bool) -> Report {
    let mut rom = vec![0xFF; 0x8000];
    rom[..boot.len()].copy_from_slice(boot);
    if boot.len() <= 0x10 {
        rom[0x10..0x12].copy_from_slice(&[0x18, 0xFE]);
    }
    rom[0x38..0x3A].copy_from_slice(&[0xED, 0x4D]);
    rom[0x66..0x68].copy_from_slice(&[0xED, 0x45]);
    analyze(&rom, Config::new(MapperKind::None, nmi))
}

#[test]
fn reset_jump_through_unwritten_ram_reports_an_unresolved_target() {
    for nmi in [false, true] {
        let initialized = report(
            &[
                0xF3, 0x31, 0xF0, 0xDF, 0x21, 0x10, 0, 0x22, 0, 0xC1, 0x2A, 0, 0xC1, 0xE9,
            ],
            nmi,
        );
        assert!(!initialized.stats.truncated);
        assert!(initialized.instructions.keys().any(|loc| loc.addr == 0x10));
        assert!(initialized.unresolved.is_empty());

        let cold = report(&[0xF3, 0x31, 0xF0, 0xDF, 0x2A, 0, 0xC1, 0xE9], nmi);
        assert!(!cold.stats.truncated);
        assert!(cold.instructions.keys().any(|loc| loc.addr == 7));
        assert!(!cold.instructions.keys().any(|loc| loc.addr == 0x10));
        let sites: Vec<_> = cold
            .unresolved
            .iter()
            .filter(|(_, kinds)| kinds.contains(&UnresolvedKind::Jump))
            .map(|(loc, _)| loc.addr)
            .collect();
        assert_eq!(
            sites,
            [7],
            "the reset path must report its cold RAM target (NMI={nmi})"
        );
    }
}

#[test]
fn direct_transfer_to_unwritten_work_ram_is_reported_without_guessing_code() {
    let known = report(
        &[
            0xF3, 0x31, 0xF0, 0xDF, 0x21, 0x18, 0xFE, 0x22, 0x00, 0xC8, 0xC3, 0x00, 0xC8,
        ],
        false,
    );
    assert!(!known.stats.truncated);
    assert!(known.instructions.keys().any(|loc| loc.addr == 0xC800));
    assert!(known.unresolved.is_empty());

    let cold = report(&[0xF3, 0x31, 0xF0, 0xDF, 0xC3, 0x00, 0xC8], false);
    assert!(!cold.stats.truncated);
    assert!(cold.instructions.keys().any(|loc| loc.addr == 4));
    assert!(!cold.instructions.keys().any(|loc| loc.addr == 0xC800));
    let targets: Vec<_> = cold
        .unresolved
        .iter()
        .filter(|(_, kinds)| kinds.contains(&UnresolvedKind::RamUnknown))
        .map(|(loc, _)| loc.addr)
        .collect();
    assert_eq!(
        targets,
        [0xC800],
        "the direct RAM fetch must report its gap"
    );
}

#[test]
fn an_independent_writer_revisits_the_deferred_ram_instruction() {
    let result = report(
        &[
            0xF3, 0x31, 0xF0, 0xDF, 0xDB, 0xDC, 0xB7, 0xCA, 0x00, 0xC8, 0x21, 0x18, 0xFE, 0x22,
            0x00, 0xC8, 0x18, 0xFE,
        ],
        false,
    );
    assert!(!result.stats.truncated);
    assert!(result.instructions.keys().any(|loc| loc.addr == 13));
    assert!(result.instructions.keys().any(|loc| loc.addr == 0xC800));
    assert!(result.unresolved.is_empty());
}

#[test]
fn a_writer_found_in_a_later_cold_pass_does_not_leave_a_stale_fetch_gap() {
    let result = report(
        &[
            0xF3, 0x31, 0xF0, 0xDF, 0x3A, 0x00, 0xC1, 0xB7, 0xCA, 0x00, 0xC8, 0x3A, 0x01, 0xC1,
            0xB7, 0xC2, 0x18, 0x00, 0x21, 0x18, 0xFE, 0x22, 0x00, 0xC8, 0x18, 0xFE,
        ],
        false,
    );
    assert!(!result.stats.truncated);
    assert!(result.instructions.keys().any(|loc| loc.addr == 21));
    assert!(result.instructions.keys().any(|loc| loc.addr == 0xC800));
    assert!(result.unresolved.is_empty());
}

#[test]
fn a_later_writer_completes_the_opcode_after_a_known_ram_prefix() {
    let result = report(
        &[
            0xF3, 0x31, 0xF0, 0xDF, 0x3E, 0xED, 0x32, 0x00, 0xC8, 0x3A, 0x00, 0xC1, 0xB7, 0xCA,
            0x00, 0xC8, 0x3A, 0x01, 0xC1, 0xB7, 0xC2, 0x22, 0x00, 0x3E, 0x44, 0x32, 0x01, 0xC8,
            0x21, 0x18, 0xFE, 0x22, 0x02, 0xC8, 0x18, 0xFE,
        ],
        false,
    );
    assert!(!result.stats.truncated);
    assert!(result.instructions.keys().any(|loc| loc.addr == 13));
    assert!(result.instructions.keys().any(|loc| loc.addr == 25));
    assert!(result.instructions.keys().any(|loc| loc.addr == 31));
    assert!(
        result.instructions.iter().any(|(loc, &len)| {
            loc.addr == 0xC800
                && len == 2
                && matches!(&loc.src, relift_sms_analyze::CodeSrc::Ram { bytes } if bytes.as_slice() == [0xED, 0x44])
        }),
        "the later writer must complete the known prefix"
    );
    assert!(result.instructions.keys().any(|loc| loc.addr == 0xC802));
    assert!(
        result.unresolved.is_empty(),
        "late prefix completion left a stale gap"
    );
}

#[test]
fn a_cold_trailing_byte_matters_only_when_the_opcode_needs_it() {
    for opcode in [0xC9, 0xED] {
        let result = report(
            &[
                0xF3, 0x31, 0xF0, 0xDF, 0x3E, opcode, 0x32, 0x00, 0xC8, 0xCD, 0x00, 0xC8, 0x18,
                0xFE,
            ],
            false,
        );
        assert!(!result.stats.truncated);
        if opcode == 0xC9 {
            assert!(result.instructions.keys().any(|loc| loc.addr == 0xC800));
            assert!(result.instructions.keys().any(|loc| loc.addr == 12));
            assert!(result.unresolved.is_empty());
        } else {
            assert!(!result.instructions.keys().any(|loc| loc.addr == 0xC800));
            assert!(!result.instructions.keys().any(|loc| loc.addr == 12));
            assert!(result.assumed_returns.is_empty());
            assert_eq!(result.unresolved.len(), 1);
            assert!(result.unresolved.iter().any(|(loc, kinds)| {
                loc.addr == 0xC800
                    && matches!(&loc.src, relift_sms_analyze::CodeSrc::Ram { bytes } if bytes.as_slice() == [0xED])
                    && kinds.contains(&UnresolvedKind::RamUnknown)
            }));
        }
    }
}

#[test]
fn a_rom_prefix_at_the_ram_boundary_keeps_its_existing_classification() {
    let mut rom = vec![0xFF; 0xC000];
    rom[..4].copy_from_slice(&[0xF3, 0xC3, 0xFF, 0xBF]);
    rom[0xBFFF] = 0xED;
    let result = analyze(&rom, Config::new(MapperKind::None, false));
    assert!(!result.stats.truncated);
    assert!(!result.instructions.keys().any(|loc| loc.addr == 0xBFFF));
    assert_eq!(result.unresolved.len(), 1);
    assert!(result.unresolved.iter().any(|(loc, kinds)| {
        loc.addr == 0xBFFF && kinds.len() == 1 && kinds.contains(&UnresolvedKind::BankUnknown)
    }));
}

#[test]
fn a_short_ram_jump_never_decodes_a_missing_operand_as_zero() {
    let mut rom = vec![0xFF; 0x8000];
    let code = [
        0xF3, 0x31, 0xF0, 0xDF, 0x21, 0xC3, 0x40, 0x22, 0x00, 0xC8, 0x3A, 0x00, 0xC1, 0xB7, 0xCA,
        0x00, 0xC8, 0x3A, 0x01, 0xC1, 0xB7, 0xC2, 0x1D, 0x00, 0x3E, 0x23, 0x32, 0x02, 0xC8, 0x18,
        0xFE,
    ];
    rom[..code.len()].copy_from_slice(&code);
    for addr in [0x0040, 0x2340] {
        rom[addr..addr + 2].copy_from_slice(&[0x18, 0xFE]);
    }
    let result = analyze(&rom, Config::new(MapperKind::None, false));
    assert!(!result.stats.truncated);
    assert!(result.instructions.keys().any(|loc| loc.addr == 26));
    assert!(
        !result.instructions.keys().any(|loc| loc.addr == 0x0040),
        "an unavailable operand must not invent a zero-filled target"
    );
    assert!(result.instructions.keys().any(|loc| loc.addr == 0x2340));
    assert!(result.unresolved.is_empty());
}

#[test]
fn discovery_distinguishes_an_unwritten_operand_from_a_written_zero() {
    for written in [false, true] {
        let mut rom = vec![0xFF; 0x8000];
        let boot = [0xF3, 0x21, 0xC3, 0x40, 0x22, 0x00, 0xC8];
        rom[..boot.len()].copy_from_slice(&boot);
        let end = if written {
            let store = [0x3E, 0x00, 0x32, 0x02, 0xC8];
            let end = boot.len() + store.len();
            rom[boot.len()..end].copy_from_slice(&store);
            end
        } else {
            boot.len()
        };
        rom[end..end + 3].copy_from_slice(&[0xC3, 0x00, 0xC8]);
        rom[0x40..0x42].copy_from_slice(&[0x18, 0xFE]);
        let result = analyze(&rom, Config::new(MapperKind::None, false));
        assert!(!result.stats.truncated);
        assert_eq!(
            result.instructions.keys().any(|loc| loc.addr == 0x40),
            written
        );
        assert_eq!(
            result.instructions.keys().any(|loc| loc.addr == 0xC800),
            written
        );
        assert_eq!(result.unresolved.len(), usize::from(!written));
        if !written {
            assert!(result.unresolved.iter().any(|(loc, kinds)| {
                loc.addr == 0xC800
                    && matches!(&loc.src, relift_sms_analyze::CodeSrc::Ram { bytes } if bytes.as_slice() == [0xC3, 0x40])
                    && kinds.contains(&UnresolvedKind::RamUnknown)
            }));
        }
    }
}

#[test]
fn discovery_keeps_an_instruction_with_a_live_written_ram_operand() {
    let result = report(
        &[
            0xF3, 0x31, 0xF0, 0xDF, 0x3E, 0x3E, 0x32, 0x00, 0xC8, 0xDB, 0xDC, 0x32, 0x01, 0xC8,
            0x21, 0x18, 0xFE, 0x22, 0x02, 0xC8, 0xC3, 0x00, 0xC8,
        ],
        false,
    );
    assert!(!result.stats.truncated);
    assert!(
        result
            .instructions
            .iter()
            .any(|(loc, &len)| loc.addr == 0xC800 && len == 2)
    );
    assert!(result.instructions.keys().any(|loc| loc.addr == 0xC802));
    assert!(result.unresolved.is_empty());
}
