use relift_cpu_z80_analyze::{CodeSrc, Loc, Report};
use relift_ticalc_analyze::analyze;
use relift_ticalc_formats::Model;

const FIRST: u16 = 0x2040;
const SECOND: u16 = 0x2250;

fn interrupt_image(prefix: &[u8]) -> Vec<u8> {
    let mut rom = vec![0xFF; 0x8000];
    let mut reset = vec![0xF3, 0x31, 0xF0, 0xFF];
    reset.extend_from_slice(prefix);
    reset.extend([0xED, 0x47, 0xED, 0x5E, 0xFB, 0x00, 0x18, 0xFE]);
    rom[..reset.len()].copy_from_slice(&reset);
    rom[0x21FE..=0x2200].copy_from_slice(&[0x60, 0x40, 0x20]);
    rom[0x23FE..=0x2400].copy_from_slice(&[0x70, 0x50, 0x22]);
    for addr in [FIRST, SECOND, 0x2050, 0x2240, 0x0060, 0x1070] {
        let at = usize::from(addr);
        rom[at..at + 2].copy_from_slice(&[0xED, 0x4D]);
    }
    rom
}

fn known_handler(report: &Report, addr: u16) -> bool {
    let loc = Loc {
        addr,
        src: CodeSrc::Rom { bank: 0 },
    };
    report.entries.contains(&loc) && report.instructions.get(&loc) == Some(&2)
}

#[test]
fn a_single_i_reads_the_actual_odd_bus_vector() {
    let report = analyze(&interrupt_image(&[0x3E, 0x21]), Model::Ti84pse);
    assert!(!report.stats.truncated);
    assert!(known_handler(&report, FIRST));
    assert!(!known_handler(&report, SECOND));
    assert!(!known_handler(&report, 0x4060));
}

#[test]
fn finite_i_values_keep_the_two_complete_interrupt_targets() {
    let prefix = [
        0xDB, 0xAA, 0xE6, 1, 0x28, 4, 0x3E, 0x21, 0x18, 2, 0x3E, 0x23,
    ];
    let report = analyze(&interrupt_image(&prefix), Model::Ti84pse);
    assert!(!report.stats.truncated);
    for impossible in [0x2050, 0x2240, 0x4060, 0x5070] {
        assert!(!known_handler(&report, impossible));
    }
    assert!(
        known_handler(&report, FIRST) && known_handler(&report, SECOND),
        "both modeled complete IM2 vector targets must be discovered"
    );
}

#[test]
fn unknown_i_does_not_select_a_vector() {
    let report = analyze(&interrupt_image(&[0xDB, 0xAA]), Model::Ti84pse);
    assert!(!report.stats.truncated);
    assert!(report.entries.iter().all(|loc| loc.addr == 0));
}

#[test]
fn opaque_ram_vector_does_not_select_a_handler() {
    let prefix = [
        0xDB, 0xAA, 0x67, 0xDB, 0xAA, 0x6F, 0x22, 0xFF, 0xC4, 0x3E, 0xC4,
    ];
    let report = analyze(&interrupt_image(&prefix), Model::Ti84pse);
    assert!(!report.stats.truncated);
    assert!(report.entries.iter().all(|loc| loc.addr == 0));
}

#[test]
fn existing_finite_ram_vectors_still_reach_their_handlers() {
    let prefix = [
        0x21, 0x40, 0x20, 0x22, 0xFF, 0xC4, 0x21, 0x50, 0x22, 0x22, 0xFF, 0xC5, 0xDB, 0xAA, 0xE6,
        1, 0xF6, 0xC4,
    ];
    let report = analyze(&interrupt_image(&prefix), Model::Ti84pse);
    assert!(!report.stats.truncated);
    for addr in [FIRST, SECOND] {
        assert_eq!(
            report.instructions.get(&Loc {
                addr,
                src: CodeSrc::Rom { bank: 0 }
            }),
            Some(&2)
        );
    }
}

#[test]
fn finite_i_does_not_use_opaque_ram_as_a_vector() {
    let prefix = [
        0xDB, 0xAA, 0xE6, 1, 0x28, 4, 0x3E, 0x21, 0x18, 2, 0x3E, 0xC4,
    ];
    let report = analyze(&interrupt_image(&prefix), Model::Ti84pse);
    assert!(!report.stats.truncated);
    assert!(known_handler(&report, FIRST));
    assert!(
        report
            .entries
            .iter()
            .all(|loc| [0, FIRST].contains(&loc.addr))
    );
}
