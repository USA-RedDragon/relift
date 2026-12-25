//! The 6510 against the NMOS 6502: the same core, so every opcode and
//! interrupt entry lifts to the same block; the I/O port is the machine's.

use relift_cpu_mos6502::{ENTRY, Options, Variant, lift_bytes};
use relift_ir::IoMap;

fn opts(variant: Variant) -> Options {
    let mut o = Options::new(IoMap::default());
    o.variant = variant;
    o
}

#[test]
fn every_opcode_lifts_as_on_the_nmos_part() {
    let (n, m) = (opts(Variant::Nmos), opts(Variant::Mos6510));
    for op in 0..=u8::MAX {
        let bytes = [op, 0x34, 0x12];
        let a = lift_bytes(&bytes, 0x0400, &n).map(|l| (l.block, l.len));
        let b = lift_bytes(&bytes, 0x0400, &m).map(|l| (l.block, l.len));
        assert_eq!(a, b, "opcode {op:02x}");
    }
}

#[test]
fn every_entry_lifts_as_on_the_nmos_part() {
    for e in 0..3 {
        let a = lift_bytes(&[], ENTRY + e, &opts(Variant::Nmos)).map(|l| l.block);
        let b = lift_bytes(&[], ENTRY + e, &opts(Variant::Mos6510)).map(|l| l.block);
        assert!(a.is_ok(), "entry {e}");
        assert_eq!(a, b, "entry {e}");
    }
}

#[test]
fn the_port_is_at_zero_and_one() {
    assert_eq!(Variant::Mos6510.io_port(), Some([0x0000, 0x0001]));
    assert_eq!(Variant::Nmos.io_port(), None);
    assert!(!Variant::Mos6510.cmos());
    assert_eq!(Variant::Mos6510.set(), Variant::Nmos.set());
}
