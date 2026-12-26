use relift_cpu_z80_analyze::{CodeSrc, Report, UnresolvedKind};
use relift_ticalc_analyze::analyze_with_budget;
use relift_ticalc_formats::Model;

fn image(code: &[u8], data: &[u8]) -> Vec<u8> {
    let mut rom = vec![0xFF; 0x8000];
    rom[..code.len()].copy_from_slice(code);
    rom[0x100..0x100 + data.len()].copy_from_slice(data);
    rom
}

fn ram_insns(r: &Report) -> Vec<u16> {
    r.instructions
        .keys()
        .filter(|l| matches!(l.src, CodeSrc::Ram { .. }))
        .map(|l| l.addr)
        .collect()
}

#[test]
fn a_jump_into_zeroed_ram_stops_unwritten() {
    let code = [
        0x21, 0x00, 0xC0, 0x36, 0x00, 0x11, 0x01, 0xC0, 0x01, 0xFF, 0x00, 0xED, 0xB0, 0xC3, 0x00,
        0xC0,
    ];
    let r = analyze_with_budget(&image(&code, &[]), Model::Ti84pse, 100_000);
    assert!(ram_insns(&r).is_empty(), "{:x?}", ram_insns(&r));
    let stop = r.unresolved.iter().find(|(l, _)| l.addr == 0xC000);
    assert!(
        stop.is_some_and(|(_, k)| k.contains(&UnresolvedKind::RamUnwritten)),
        "{:?}",
        r.unresolved
    );
    assert!(!r.stats.truncated);
}

#[test]
fn code_copied_from_flash_is_found_at_its_run_address() {
    let code = [
        0x21, 0x00, 0x01, 0x11, 0x00, 0xC3, 0x01, 0x04, 0x00, 0xED, 0xB0, 0xC3, 0x00, 0xC3,
    ];
    let data = [0x3E, 0x01, 0x18, 0xFE];
    let r = analyze_with_budget(&image(&code, &data), Model::Ti84pse, 100_000);
    assert_eq!(ram_insns(&r), vec![0xC300, 0xC302]);
    assert!(!r.stats.truncated);
}

#[test]
fn two_rom_copies_at_one_ram_address_keep_distinct_encodings() {
    let code = [
        0xdb, 0xaa, 0xe6, 1, 0x28, 5, 0x21, 0x00, 0x01, 0x18, 3, 0x21, 0x04, 0x01, 0x11, 0x00,
        0xc3, 0x01, 4, 0, 0xed, 0xb0, 0xc3, 0x00, 0xc3,
    ];
    let data = [0x3e, 1, 0x18, 0xfe, 0x3e, 2, 0x18, 0xfe];
    let r = relift_ticalc_analyze::analyze(&image(&code, &data), Model::Ti84pse);
    let variants: Vec<_> = r
        .instructions
        .keys()
        .filter_map(|l| match &l.src {
            CodeSrc::Ram { bytes } if l.addr == 0xc300 => Some(bytes.as_slice()),
            _ => None,
        })
        .collect();
    assert_eq!(variants, [&[0x3e, 1], &[0x3e, 2]]);
    assert!(!r.stats.truncated);
}

#[test]
fn unknown_ram_page_never_becomes_a_flash_page() {
    let code = [0xdb, 0xaa, 0xd3, 5, 0xc3, 0, 0xc0];
    let r = relift_ticalc_analyze::analyze(&image(&code, &[]), Model::Ti84pse);
    assert!(!r.instructions.keys().any(|l| l.addr == 0xc000));
    assert!(
        r.unresolved
            .iter()
            .any(|(l, k)| { l.addr == 0xc000 && k.contains(&UnresolvedKind::BankUnknown) })
    );
}
