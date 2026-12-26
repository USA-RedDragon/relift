//! The 65SC02 has no RMB, SMB, BBR, BBS, WAI or STP: their opcodes are
//! one-byte, one-cycle NOPs (G65SC02 data sheet; MAME's 65SC02). The
//! Synertek set keeps the widths of its SingleStepTests data.

use relift_cpu_mos6502::{Options, Variant, lift_bytes};
use relift_ir::IoMap;

fn len(variant: Variant, op: u8) -> u16 {
    let mut o = Options::new(IoMap::memory());
    o.variant = variant;
    lift_bytes(&[op, 0x10, 0x20, 0x30], 0x0400, &o)
        .expect("lifts")
        .len
}

#[test]
fn bit_instruction_wai_and_stp_opcodes_are_one_byte_nops() {
    for row in 0..16u8 {
        for col in [0x07u8, 0x0F] {
            assert_eq!(
                len(Variant::Sc02, row << 4 | col),
                1,
                "{:#04x}",
                row << 4 | col
            );
        }
    }
    assert_eq!(len(Variant::Sc02, 0xCB), 1);
    assert_eq!(len(Variant::Sc02, 0xDB), 1);
}

#[test]
fn the_synertek_set_keeps_its_singlesteptests_widths() {
    assert_eq!(len(Variant::Synertek, 0x07), 2);
    assert_eq!(len(Variant::Synertek, 0x0F), 3);
    assert_eq!(len(Variant::Synertek, 0xCB), 1);
    assert_eq!(len(Variant::Synertek, 0xDB), 2);
}
