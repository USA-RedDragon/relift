use relift_sms_analyze::{CodeSrc, Config, Report, analyze};
use relift_sms_formats::MapperKind;

const PAGE: usize = 0x2000;
const PAGES: usize = 16;

fn present(report: &Report, addr: u16, unit: u32) -> bool {
    report
        .instructions
        .keys()
        .any(|loc| loc.addr == addr && loc.src == CodeSrc::Cart { unit })
}

#[test]
fn korean_8k_mappers_keep_switchable_pages_distinct_in_discovery() {
    for (mapper, reset) in [(MapperKind::KoreaMsx, 0), (MapperKind::Nemesis, PAGES - 1)] {
        let mut rom = vec![0xFF; PAGES * PAGE];
        for bank in 0..PAGES {
            rom[bank * PAGE + 0x100] = 0xC9;
        }
        let windows = [0x0100u16, 0x2100, 0x4100, 0x6100, 0x8100, 0xA100];
        let selected = [(0u16, 4usize, 9u8), (1, 5, 10), (2, 2, 11), (3, 3, 12)];
        let mut boot = vec![0xF3, 0x31, 0xF0, 0xDF];
        for address in windows {
            let [lo, hi] = address.to_le_bytes();
            boot.extend([0xCD, lo, hi]);
        }
        for (register, window, bank) in selected {
            let [reg_lo, reg_hi] = register.to_le_bytes();
            let [lo, hi] = windows[window].to_le_bytes();
            boot.extend([0x3E, 16 + bank, 0x32, reg_lo, reg_hi, 0xCD, lo, hi]);
        }
        boot.extend([0x3E, 8, 0x32, 0x04, 0x00]);
        for address in windows {
            let [lo, hi] = address.to_le_bytes();
            boot.extend([0xCD, lo, hi]);
        }
        boot.extend([0x21, 0x40, 0x25, 0x22, 0x00, 0xC1, 0x2A, 0x00, 0xC1, 0xE9]);
        rom[reset * PAGE..reset * PAGE + boot.len()].copy_from_slice(&boot);
        rom[0x2540..0x2542].copy_from_slice(&[0x18, 0xFE]);
        let mut config = Config::new(mapper, false);
        config.budget = 100_000;
        let report = analyze(&rom, config);
        assert!(present(&report, 0, reset as u32), "{mapper:?}: reset unit");
        assert!(!report.stats.truncated);
        assert!(
            report.unresolved.is_empty(),
            "{mapper:?}: {:?}",
            report.unresolved
        );
        assert!(present(&report, 0x2540, 1), "{mapper:?}: ordinary WRAM");
        for (window, address) in windows.into_iter().enumerate() {
            let bank = if window == 0 { reset } else { window };
            assert!(
                present(&report, address, bank as u32),
                "{mapper:?}: reset window {window}"
            );
            assert!(
                !present(&report, address, 8),
                "{mapper:?}: selectors outside 0..=3 ignored"
            );
        }
        for (_, window, bank) in selected {
            assert!(
                present(&report, windows[window], u32::from(bank)),
                "{mapper:?}: remapped window {window}"
            );
            for (other, address) in windows.into_iter().enumerate() {
                if other != window {
                    assert!(
                        !present(&report, address, u32::from(bank)),
                        "{mapper:?}: wrong window {other}"
                    );
                }
            }
        }
    }
}

#[test]
fn korean_8k_discovery_never_treats_adjacent_physical_pages_as_adjacent_cpu_windows() {
    let mut rom = vec![0xFF; PAGES * PAGE];
    let boot = [
        0xF3, 0x31, 0xF0, 0xDF, 0xCD, 0xFF, 0x1F, 0x3E, 0x09, 0x32, 0x02, 0x00, 0xC3, 0xFF, 0x3F,
    ];
    rom[..boot.len()].copy_from_slice(&boot);
    rom[0x1FFF] = 0xC9;
    rom[0x3FFF] = 0xC3;
    rom[2 * PAGE..2 * PAGE + 2].copy_from_slice(&[0, 0x16]);
    rom[9 * PAGE..9 * PAGE + 2].copy_from_slice(&[0, 0x12]);
    for addr in [0x1200, 0x1600] {
        rom[addr..addr + 2].copy_from_slice(&[0x18, 0xFE]);
    }
    let mut config = Config::new(MapperKind::KoreaMsx, false);
    config.budget = 100_000;
    let report = analyze(&rom, config);
    assert!(!report.stats.truncated);
    assert!(present(&report, 0x1FFF, 0));
    assert!(!report.instructions.keys().any(|loc| loc.addr == 0x3FFF));
    assert!(
        !report
            .instructions
            .keys()
            .any(|loc| matches!(loc.addr, 0x1200 | 0x1600))
    );
    assert_eq!(report.unresolved.len(), 1);
    assert!(report.unresolved.iter().any(|(loc, kinds)| {
        loc.addr == 0x3FFF
            && loc.src == CodeSrc::Cart { unit: 1 }
            && kinds.contains(&relift_sms_analyze::UnresolvedKind::BankUnknown)
    }));
}
