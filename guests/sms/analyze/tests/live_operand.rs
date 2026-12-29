use relift_sms_analyze::{CodeSrc, Config, UnresolvedKind, analyze};
use relift_sms_formats::MapperKind;

#[test]
fn written_opaque_jump_operand_must_not_select_a_zero_padded_target() {
    let mut rom = vec![0xFF; 0x8000];
    let boot = [
        0xF3, 0x31, 0xF0, 0xDF, 0x21, 0xC3, 0x40, 0x22, 0x00, 0xC8, 0xDB, 0xDC, 0x32, 0x02, 0xC8,
        0xC3, 0x00, 0xC8,
    ];
    rom[..boot.len()].copy_from_slice(&boot);
    rom[0x40..0x42].copy_from_slice(&[0x18, 0xFE]);
    let result = analyze(&rom, Config::new(MapperKind::None, false));
    assert!(!result.stats.truncated);
    assert!(result.instructions.iter().any(|(loc, &len)| {
        loc.addr == 0xC800 && len == 3 && matches!(loc.src, CodeSrc::Ram { .. })
    }));
    assert!(
        !result.instructions.keys().any(|loc| loc.addr == 0x40),
        "an opaque written operand must not invent a zero-filled target"
    );
    assert_eq!(result.unresolved.len(), 1);
    assert!(
        result
            .unresolved
            .iter()
            .any(|(loc, kinds)| { loc.addr == 0xC800 && kinds.contains(&UnresolvedKind::Jump) })
    );
}

#[test]
fn opaque_ram_operand_must_not_hide_a_later_unwritten_byte() {
    let mut rom = vec![0xFF; 0x8000];
    let boot = [
        0xF3, 0x31, 0xF0, 0xDF, 0x3E, 0xC3, 0x32, 0x00, 0xC8, 0xDB, 0xDC, 0x32, 0x01, 0xC8, 0xC3,
        0x00, 0xC8,
    ];
    rom[..boot.len()].copy_from_slice(&boot);
    let result = analyze(&rom, Config::new(MapperKind::None, false));
    assert!(!result.stats.truncated);
    assert!(result.instructions.keys().any(|loc| loc.addr == 14));
    assert!(
        result.unresolved.iter().any(|(loc, kinds)| {
            loc.addr == 0xC800 && kinds.contains(&UnresolvedKind::RamUnknown)
        }),
        "an opaque operand must not suppress the unwritten suffix report"
    );
    assert!(!result.instructions.keys().any(|loc| loc.addr == 0xC800));
}
