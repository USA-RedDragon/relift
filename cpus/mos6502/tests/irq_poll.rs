//! CLI, SEI and PLP hand the I flag from before them to the interrupt poll
//! (the `mos6502_poll` intrinsic), so their change of I counts from the next
//! instruction on; RTI and the other instructions do not.

use relift_cpu_mos6502::{Options, POLL, Variant, lift_bytes};
use relift_ir::{IoMap, Op};

fn polls(variant: Variant, code: &[u8]) -> bool {
    let mut o = Options::new(IoMap::memory());
    o.variant = variant;
    let l = lift_bytes(code, 0x0400, &o).expect("lifts");
    l.block
        .insts
        .iter()
        .any(|i| matches!(&i.op, Op::Intrinsic(c) if c.name == POLL))
}

#[test]
fn cli_sei_and_plp_poll_with_the_old_i_on_every_variant() {
    for v in Variant::ALL {
        for op in [0x58u8, 0x78, 0x28] {
            assert!(polls(v, &[op, 0, 0]), "{v:?} {op:#04x}");
        }
        for op in [0x40u8, 0xEA, 0x08, 0x18] {
            assert!(!polls(v, &[op, 0, 0]), "{v:?} {op:#04x}");
        }
    }
}
