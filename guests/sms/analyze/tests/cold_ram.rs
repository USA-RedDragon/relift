use relift_sms_analyze::{Config, Report, UnresolvedKind, analyze};
use relift_sms_formats::MapperKind;

fn report(boot: &[u8], nmi: bool) -> Report {
    let mut rom = vec![0xFF; 0x8000];
    rom[..boot.len()].copy_from_slice(boot);
    rom[0x10..0x12].copy_from_slice(&[0x18, 0xFE]);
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
